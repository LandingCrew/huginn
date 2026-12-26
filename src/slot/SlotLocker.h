#pragma once

#include <optional>

#include "SlotAssignment.h"
#include "SlotSettings.h"
#include "core/CombatUpsert.h"
#include "override/OverrideConditions.h"
#include "telemetry/SoakMetrics.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <mutex>
#include <span>

namespace Huginn::Slot
{
    // =============================================================================
    // SLOT LOCK CONFIGURATION
    // =============================================================================
    // Configures the temporal stability behavior for slot locking.
    // These settings can be tuned via INI file for player preference.
    // =============================================================================

    struct SlotLockConfig
    {
        float lockDurationMs = 3000.0f;      // Default lock duration (3 seconds). Set to 0 to disable locking.
        float minLockDurationMs = 500.0f;    // Minimum time before lock can break
        bool lockOnFill = true;              // Lock when slot fills from empty
        bool overridesBreakLock = true;      // Allow high-priority overrides to break locks
        int immediateBreakPriority = 50;     // Overrides at or above this priority bypass minLockDurationMs
        // In combat, the lock a key gets instead of lockDurationMs (core/CombatLock.h):
        // -1 = freeze until combat ends, 0 = use lockDurationMs, else ms (<= 120000).
        float combatLockDurationMs = -1.0f;
        // In combat with no enemy tracked for this long, the combat lock lets go
        // as if combat had ended (core::CombatPresence). 0 = follow the game's
        // combat flag alone. Seconds, 0-60.
        float combatNoEnemyReleaseSec = 5.0f;
        // Combat upsert (core/CombatUpsert.h; 0.24.29): a key holds its item
        // through a fight, and a challenger takes it only when its score beats
        // the key's item by combatChallengerMargin (fCombatChallengerMargin,
        // score units, 0-20; below 0 = off: the freeze is absolute) and it has
        // been on the memoryless page for combatWantedSec (fCombatWantedSec,
        // 0-30 s): a want that flickers for a second never moves a key.
        float combatChallengerMargin = 1.0f;
        float combatWantedSec = 1.5f;
        // At most one upsert per key per this many seconds. 0 = no limit.
        float combatUpsertCooldownSec = 0.0f;
        // 0.24.41: a lead this wide (fCombatUpsertSkipSpacingLead, score
        // units, 0-20; off at 0 or at or under the margin) lands inside the
        // page's 3 s spacing (core/CombatUpsert.h SkipSpacingLead).
        float combatUpsertSkipSpacingLead = 3.0f;
    };

    // =============================================================================
    // LOCKED SLOT STATE
    // =============================================================================
    // Tracks the lock state for a single slot, including the locked assignment
    // and remaining lock duration.
    // =============================================================================

    struct LockedSlot
    {
        // The locked assignment. INVARIANT: the embedded candidate's name view
        // is blanked on storage (see TruncateCandidateViews) — registry
        // reconcile can invalidate it between pipeline runs. Read the owned
        // assignment.name instead.
        SlotAssignment assignment;
        float remainingMs = 0.0f;            // Time remaining on lock
        float totalDurationMs = 0.0f;        // Original lock duration (for elapsed calculation)
        bool isLocked = false;               // Whether this slot is currently locked

        // Track previous assignment for "confirmed" detection
        RE::FormID previousFormID = 0;       // FormID from last frame
        bool hadContent = false;             // Was non-empty last frame

        // Taken under the combat lock (fCombatLockDurationMs): `frozen` = no
        // timer at all until combat ends. SetInCombat(false) turns these back
        // into normal locks timed from the end of combat.
        bool combatLock = false;
        bool frozen = false;
        // When the lock was taken: a frozen lock's timer does not run, so its
        // age (for fMinLockDurationMs) comes from here.
        std::chrono::steady_clock::time_point lockedAt{};
        // Under a combat lock, set once the lock is fMinLockDurationMs old: the
        // tick that crosses it forces one pipeline run, so a non-urgent
        // override waiting on that minimum is placed then (nothing else wakes
        // the pipeline for it; a frozen lock never expires).
        bool minAgeWakeDone = false;

        // Sticky post-activation lock (LockSlotForActivation): a deliberate 10s
        // hold that OnItemUsed must not break when asked to respect it, so a
        // just-activated item stays visible even after it's consumed.
        bool isActivationLock = false;

        // A Swap Back undo settle (SettleAfterUndo, core/UndoSettle.h): the
        // lock holds what the key showed at the undo, as an ordinary item, for
        // the settle time. When it runs out, `lockNextFill` makes the next fill
        // lock even if it is the same item; cleared by that run.
        bool settling = false;
        bool lockNextFill = false;
        // The last settle started on this key: which item, and when. A late
        // report of the same undo inside the repeat window does nothing.
        RE::FormID lastSettleFormID = 0;
        std::chrono::steady_clock::time_point lastSettleAt{};

        // Combat upsert (core/CombatUpsert.h): when this key last took one,
        // and when the player last pressed it (NoteKeyPress). Epoch = never.
        std::chrono::steady_clock::time_point lastUpsertAt{};
        std::chrono::steady_clock::time_point lastPressAt{};
        float pressHoldMs = 0.0f;   // how long that press keeps the key from an upsert (at least the floor)

        // Churn telemetry. What the player was SHOWN in this slot last run --
        // post-dedup, which `assignment` above is not: an unlocked slot stores
        // the allocator's pick even when dedup then cleared it.
        RE::FormID shownFormID = 0;
        uint16_t shownUniqueID = 0;
        bool shownEmpty = true;
        bool shownWildcard = false;
        bool shownRemembered = false;
        std::string shownName;
        // When the shown NAME arrived, and what the key showed before it: the
        // key's age as the player sees it. Stamped on every visible change --
        // page switches and the post-load baseline included, same-name swaps
        // not. Read by tenure and by GetKeyAge.
        std::chrono::steady_clock::time_point shownSince{};
        std::string prevName;
        // 0.24.61: the item the effect repeat discount put on this key
        // (SlotAssignment::effectRepeat), kept while the allocation keeps
        // asking for it behind a lock, so the change that shows it counts as
        // the heartbeat's `effect`. 0 = none.
        RE::FormID effectFormID = 0;
        uint16_t effectUniqueID = 0;

        // Why this slot's last lock let go (expiry, OnItemUsed, a page switch,
        // an override break), held until the slot next locks, so the change
        // that lock release allowed can be attributed to it. Unheld = nothing
        // recorded.
        Telemetry::SlotChange releaseCause = Telemetry::SlotChange::Unheld;
    };

    // =============================================================================
    // SLOT LOCKER
    // =============================================================================
    // Provides temporal stability for slot assignments by "locking" slots for a
    // configurable duration after they receive new content.
    //
    // PROBLEM SOLVED:
    //   Recommendations disappear when context changes, creating frustrating UX:
    //   - Player underwater -> Waterbreathing appears -> Player surfaces to cast
    //     -> Context gone -> Spell disappears before player can use it
    //
    // SOLUTION:
    //   Lock slot assignments for a configurable duration (default 3 seconds),
    //   allowing the player time to act on recommendations even if the triggering
    //   context changes.
    //
    // PIPELINE POSITION:
    //   SlotAllocator (stateless) -> [SlotLocker (stateful)] -> Widget/Wheeler
    //
    // THREAD SAFETY:
    //   SlotLocker is primarily accessed from the update loop's thread (Update,
    //   ApplyLocks): a game job thread in gameplay, the main thread in menus
    //   (UpdateLoop.cpp, THREADS above OnUpdate). Wheeler callbacks may call
    //   OnItemUsed / LockSlotForActivation from a different thread.  All public
    //   methods are guarded by m_mutex.
    // =============================================================================

    class SlotLocker
    {
    public:
        static SlotLocker& GetSingleton();

        /// How long key `slotIndex` of the displayed page has shown its item,
        /// and what it showed before -- one locked read, so the two always
        /// describe the same change. nullopt before the key's first fill.
        struct KeyAge
        {
            float ageSec = 0.0f;
            std::string wasName;
        };
        [[nodiscard]] std::optional<KeyAge> GetKeyAge(size_t slotIndex) const;

        /// What OnItemUsed is told about the item. Gone: none is left (consumed
        /// to the last one, dropped, sold, a stale stack) -- always breaks the
        /// lock. Used: activated or one consumed, maybe more left -- breaks a
        /// normal lock so the slot can refresh, but not a combat lock, which
        /// gives way only when the item is gone.
        enum class UseKind : uint8_t { Gone, Used };

        /// Per-run facts ApplyLocks cannot see for itself.
        struct RunContext
        {
            /// Key i is the key the player pressed for the Remembrance hold
            /// shown on it (Remembrance::Entry shown on its own slot). Under a
            /// combat lock only such a hold may take a locked key.
            std::array<bool, MAX_SLOTS_PER_PAGE> remembranceOnPressedKey{};

            /// Game probe for a combat-locked key's item, asked on every run
            /// in combat (core::DecideCombatLockItemRelease): gone = a spell or
            /// shout no longer known; equipped = in the player's hands / worn.
            struct ItemState
            {
                bool gone = false;
                bool equipped = false;
            };
            std::function<ItemState(RE::FormID formID, uint16_t uniqueID)> probeItem;

            /// The held item's CURRENT data, read from what the generator
            /// gathered from the registries this run before any filter
            /// (CandidateGenerator::FindGathered), by form and stack. A held key
            /// takes its count/charge from here when the item is not in the
            /// scored list (core/HeldRefresh.h). A function so the in-game
            /// test can substitute it.
            std::function<std::optional<Candidate::CandidateVariant>(RE::FormID formID, uint16_t uniqueID)> lookupItem;

            /// A locked key's item that this page can no longer show -- a
            /// weapon or armour with no uniqueID while Wheeler drives the
            /// page's wheel (display/WheelUidFilter.h). Such a lock is released
            /// at the start of the run, whatever kind it is, so the key fills
            /// from this run's allocation (which left the item out) instead of
            /// holding a tile the wheel shows blank. Empty = nothing is.
            std::function<bool(const SlotAssignment&)> unshowable;

            /// Combat upsert inputs (core/CombatUpsert.h). The defaults (no
            /// grace, wheel closed, no holds) are what a test harness wants.
            bool wheelOpen = false;          ///< the Wheeler wheel is open: no upsert
            float pressGraceMs = 0.0f;       ///< fPressGraceMs
            /// R9, the challenger rule's line for the churn telemetry (which
            /// changes were at or under ln m + z sigma_Delta): z = Phi^-1(tau)
            /// and ln m, as the allocation read them.
            double challengerZ = 0.0;
            double challengerMinGap = 0.0;
            /// 0.24.29: this run's active-buff filters (Resist Fire with its
            /// buff running, Invisibility while invisible ...) dropped this
            /// item: the need it answers is covered, and a combat-locked key
            /// showing it takes any challenger past the wanted clock
            /// (core/CombatUpsert.h). Empty = nothing is.
            std::function<bool(RE::FormID formID, uint16_t uniqueID)> needCovered;
            /// 0.24.73: the filter reason that freed such a key, for the
            /// upsert's log line (needCovered's item); empty = unknown.
            std::function<std::string_view(RE::FormID formID, uint16_t uniqueID)> freedBy;
            /// Key i has an active Remembrance hold of its own, or shows one.
            std::array<bool, MAX_SLOTS_PER_PAGE> remembranceHoldOnKey{};
            /// 0.24.29: the page this run's ranking alone builds (no hold,
            /// seating, Remembrance or wildcard; SlotAllocator's memorylessOut),
            /// read only with haveMemorylessPage: the combat upsert's
            /// challengers and its fCombatWantedSec clock. Without it, the
            /// allocator's page (`wanted`) stands in.
            bool haveMemorylessPage = false;
            SlotAssignments memorylessPage;
            /// 0.24.29: ms the game has been suspended since launch
            /// (UpdateHandler::SuspendedMs: alt-tab, the console). The wanted
            /// clock skips what it gained since the last run: a want the
            /// player could not see does not ripen. 0 in the in-game test.
            double suspendedMs = 0.0;
            /// This run's clock for the upsert and the churn record. Epoch (the
            /// default) = steady_clock::now(); the in-game test passes later
            /// times to step past the page spacing without sleeping.
            std::chrono::steady_clock::time_point now{};
        };

        // =========================================================================
        // CONFIGURATION
        // =========================================================================

        /// Set lock configuration (call during initialization or INI reload)
        void SetConfig(const SlotLockConfig& config);

        /// Get current lock configuration (a copy, read under m_mutex: SetConfig
        /// can run from the dMenu reload while the update thread reads it).
        [[nodiscard]] SlotLockConfig GetConfig() const;

        // =========================================================================
        // MAIN API
        // =========================================================================

        /// Update lock timers. Called unconditionally from UpdateSubsystems every
        /// tick (NOT from behind the pipeline-skip gate) so locks decay in
        /// wall-clock time.
        /// @param deltaMs Milliseconds since last update
        /// @return true if any lock expired this update — the caller must force a
        ///         pipeline run (MarkPageDirty) so the freed slot's content swaps
        ///         without waiting for an unrelated state change
        [[nodiscard]] bool Update(float deltaMs);

        /// Tell the locker whether the player is in combat (every tick, before
        /// Update). Entering combat: every key on a normal lock becomes
        /// combat-locked on its item (core::DecideCombatOnset; override and
        /// Remembrance keys and an undo settle keep theirs), except a key
        /// showing a wildcard, which is released for the fight-start re-score;
        /// locks taken from now on use fCombatLockDurationMs (a wildcard's
        /// never does), and the next ApplyLocks locks every other key that
        /// shows an item. Leaving it: combat locks fall back to the normal
        /// timer counted from now (core/CombatLock.h). @return true if that
        /// released a lock (normal locking off, or a wildcard at onset) or a
        /// wildcard is showing at onset -- the caller must force a pipeline run.
        [[nodiscard]] bool SetInCombat(bool inCombat);

        /// The combat flag SetInCombat last saw: the lock's notion of combat
        /// (CombatPresence-filtered). WildcardManager reads it so no wildcard
        /// is placed while it is up (StepWildcardsForCombat in core/CombatLock.h,
        /// stepped in core/WildcardGate.h).
        [[nodiscard]] bool IsInCombat() const;

        /// 0.24.29 (review of PR #254): a waiting combat challenger's time
        /// gates (its fCombatWantedSec wait, its recent departure, the page's
        /// spacing, the wheel-close hold) have opened since the last run, so
        /// the pipeline must run although nothing it hashes changed
        /// (PipelineCoordinator::NeedsForcedRun). The time is set by each
        /// combat run (core::NextUpsertWakeMs) and cleared out of combat; a
        /// run past it sets the next. Lock-free: the skip gates ask every tick.
        [[nodiscard]] bool CombatUpsertWakeDue(std::chrono::steady_clock::time_point now) const noexcept;

        /// Restart every lock's timer at the full duration, as if each key had
        /// just changed. Called when the Wheeler wheel closes: the widget is
        /// hidden while the wheel is open, so a key that changed then is first
        /// SEEN at the close -- and its lock, started when it changed, used to
        /// run out under three seconds after the player first saw it. Also
        /// holds off the combat upsert for max(fPressGraceMs, the press floor)
        /// (core::WheelClosedRecently): the player is reaching for a key.
        void RestartLocks();

        /// Apply locking logic to raw assignments from SlotAllocator
        /// @param newAssignments Fresh assignments from SlotAllocator
        /// @param overrides Active overrides (for priority-based lock breaking)
        /// @param scored This run's full scored list, used only for churn
        ///   telemetry: the score of an item a slot just dropped, which the
        ///   assignments no longer carry. Empty = no challenger ratios.
        /// @return Stable assignments with locks applied
        [[nodiscard]] SlotAssignments ApplyLocks(
            const SlotAssignments& newAssignments,
            const Override::OverrideCollection& overrides,
            std::span<const Scoring::ScoredCandidate> scored = {},
            const RunContext& run = {});

        // =========================================================================
        // MANUAL LOCK CONTROL
        // =========================================================================

        /// Lock a slot after activation (Sticky post-activation policy)
        /// Uses a longer duration (10s) so the activated item stays visible
        void LockSlotForActivation(size_t slotIndex);

        /// Unlock a specific slot immediately
        void UnlockSlot(size_t slotIndex);

        /// A Swap Back undo put `formID` back in hand (Remembrance). If key
        /// `slotIndex` shows it, the key holds it -- as an ordinary item, so the
        /// "Swap Back" label goes on the next run -- for `settleMs`, then fills
        /// once and locks that fill (core/UndoSettle.h). A key whose lock holds
        /// the item without showing it is unlocked; a key already settling is
        /// left alone (a late second report of the same undo), and so is a key
        /// that settled for this same item less than `repeatWindowMs` ago: a
        /// Wheeler callback can arrive up to Remembrance's match window (1.5 s)
        /// after the hold ended in hand, by when the 1 s settle has filled and
        /// locked the key.
        void SettleAfterUndo(size_t slotIndex, RE::FormID formID, float settleMs, float repeatWindowMs = 0.0f);

        /// The player pressed key `slotIndex` of the displayed page (hotkey
        /// down and up, the press acting, a Wheeler activation). The key takes
        /// no combat upsert for max(fPressGraceMs, holdMs, the 500 ms floor):
        /// the input handler passes its hold threshold at key down and its
        /// double-tap window at key up (each + 100 ms), so a pending hold or
        /// tap never acts on an upsert (core/CombatUpsert.h).
        void NoteKeyPress(size_t slotIndex, float holdMs = 0.0f);

        /// Unlock all slots (e.g., on page change)
        void UnlockAll();

        // =========================================================================
        // QUERY METHODS
        // =========================================================================

        /// Read-only view of a single slot's lock state (one entry per slot).
        struct SlotLockView
        {
            bool isLocked = false;
            float remainingMs = 0.0f;
            RE::FormID previousFormID = 0;
            bool hadContent = false;
            bool frozen = false;   ///< no timer (combat freeze): remainingMs means nothing
            std::string name;      ///< the key's item's display name (the held one while locked); 0.24.6
        };

        /// Snapshot all slots' lock state under a SINGLE mutex acquisition.
        /// Prefer this over per-slot IsSlotLocked/WasConfirmed
        /// when a caller needs several slots' state in one pass (e.g. visual-state
        /// computation), which otherwise takes up to 3 lock/unlock pairs per slot.
        [[nodiscard]] std::array<SlotLockView, MAX_SLOTS_PER_PAGE> GetLockSnapshot() const;

        /// Check if a slot is currently locked
        [[nodiscard]] bool IsSlotLocked(size_t slotIndex) const;

        /// Check if slot content was confirmed (re-evaluated to same FormID)
        [[nodiscard]] bool WasConfirmed(size_t slotIndex, RE::FormID currentFormID) const;

        // =========================================================================
        // EVENT HANDLERS
        // =========================================================================

        /// Called when player uses an item (Wheeler/keyboard), or an item leaves
        /// inventory (consume/drop, from the delta-scan path). Breaks the lock on
        /// any slot containing this item so it can repopulate.
        /// @param respectActivationLock When true, does NOT break a Sticky
        ///   activation lock (LockSlotForActivation) — the delta scan passes true
        ///   so a consumed sticky item still honors its 10s visibility window.
        void OnItemUsed(RE::FormID formID, bool respectActivationLock = false, UseKind kind = UseKind::Gone);

        /// Same, for one inventory STACK rather than every stack of a form.
        ///
        /// A player carrying a tempered Iron Dagger and a plain one has two
        /// registry entries and two candidates that share a FormID. When one of
        /// them leaves, breaking both locks would evict the copy still in the
        /// pack; breaking neither leaves the slot naming a stack that is gone,
        /// which the equip path then cannot honour. So the departure names the
        /// stack.
        /// @param uniqueID The stack's ExtraUniqueID. 0 means "no instance to
        ///   speak of" — plain stock, or a category like potions and ammo where
        ///   the form IS the identity — and breaks every lock on the form, which
        ///   is what the form-wide overload above does.
        void OnItemUsed(RE::FormID formID, uint16_t uniqueID, bool respectActivationLock,
            UseKind kind = UseKind::Gone);

        /// A weapon stack left the inventory (the registry's reconcile): Gone,
        /// activation lock not respected, and EXACT-STACK -- uniqueID 0 is the
        /// plain stack and matches only a lock naming uid 0, so selling the
        /// plain dagger leaves the tempered one's key alone
        /// (core::LockMatchesStack). Every other caller keeps OnItemUsed's
        /// "uid 0 = the whole form".
        void OnStackDeparted(RE::FormID formID, uint16_t uniqueID);

        /// A plain weapon stack (form, uniqueID 0) gained its ExtraUniqueID
        /// (core/StackIdentity.h): every lock and shown record naming
        /// (formID, 0) now names (formID, newUniqueID). Nothing is unlocked;
        /// the key keeps its item and its lock kind.
        void RekeyStack(RE::FormID formID, uint16_t newUniqueID);

        /// Reset all locks (call on save load or game state reset)
        void Reset();

    private:
        SlotLocker() = default;
        ~SlotLocker() = default;
        SlotLocker(const SlotLocker&) = delete;
        SlotLocker& operator=(const SlotLocker&) = delete;

        // =========================================================================
        // CONSTANTS
        // =========================================================================

        static constexpr size_t MAX_SLOTS = MAX_SLOTS_PER_PAGE;  // From SlotSettings.h — single source of truth
        static constexpr float ACTIVATION_LOCK_MS = 10000.0f;  // 10s lock for Sticky policy

        // =========================================================================
        // STATE
        // =========================================================================

        SlotLockConfig m_config;                            // Current configuration
        std::array<LockedSlot, MAX_SLOTS> m_lockedSlots;   // Lock state per slot
        mutable std::mutex m_mutex;                         // Thread safety for callback access

        // True until the first ApplyLocks after construction or Reset(): that
        // run records what is shown without counting it as churn. A save load
        // or cell transition repopulating every slot is not the player
        // watching keys change.
        bool m_churnBaseline = true;

        // The combat flag SetInCombat last saw. Guarded by m_mutex.
        bool m_inCombat = false;
        // 0.24.29: since when each challenger has been wanted -- on the page
        // the combat upsert challenges from and on no key -- without a break
        // (fCombatWantedSec, core::CombatWantedClock). Cleared when combat
        // ends. Guarded by m_mutex.
        Core::CombatWantedClock m_wantedClock;
        // 0.24.42: when this fight's first refill check ran (NaN: none yet;
        // reset at each onset), so a young fight asks a refill to have been
        // wanted only as long as the fight has lasted.
        double m_fightStartMs = std::numeric_limits<double>::quiet_NaN();
        // 0.24.42: per key, the last "stays" line the refill wrote (item,
        // answer, the other key), so a repeat checked every run logs once.
        std::array<std::string, MAX_SLOTS> m_oneAnswerStaysLogged{};
        /// RunContext::suspendedMs as the last combat run saw it.
        double m_lastSuspendedMs = 0.0;

        // Combat upsert, page-wide (core::CombatUpsertMemory): items that
        // recently left a key, whatever moved them (never challengers until
        // UpsertRecentMs has passed), and the page's last upsert. Guarded by
        // m_mutex.
        Core::CombatUpsertMemory m_upsertMemory;
        // When the Wheeler wheel last closed (RestartLocks): no upsert for
        // max(fPressGraceMs, the press floor) after it. Epoch = not since reset.
        std::chrono::steady_clock::time_point m_wheelClosedAt{};
        // 0.24.29 (review of PR #254): when a waiting challenger's time gates
        // next open (steady ms; +inf = none). Written under m_mutex by the
        // combat run, read lock-free by CombatUpsertWakeDue.
        std::atomic<double> m_upsertWakeMs{ std::numeric_limits<double>::infinity() };

        // =========================================================================
        // INTERNAL HELPERS
        // =========================================================================

        /// OnItemUsed / OnStackDeparted: release the locks the event names.
        void ReleaseOnItemEvent(RE::FormID formID, uint16_t uniqueID, bool respectActivationLock, UseKind kind,
            bool exactStack);

        /// Determine if a new assignment should trigger a lock
        [[nodiscard]] bool ShouldLock(
            const SlotAssignment& oldAssign,
            const SlotAssignment& newAssign) const;

        /// Why an existing lock lets go this run (None = it holds).
        enum class BreakReason : uint8_t { None, Expired, Override, Remembrance, PinnedEnded, Restyle };

        /// Determine if an existing lock should be broken, and why. Under a
        /// combat lock the rules are core::DecideCombatLockBreak's.
        [[nodiscard]] BreakReason ShouldBreakLock(
            const LockedSlot& lock,
            const SlotAssignment& newAssign,
            const Override::OverrideCollection& overrides,
            bool remembranceOnPressedKey) const;

        /// Lock `slot` on `assignment` now, with the duration combat calls for.
        /// Caller holds m_mutex.
        void LockNow(LockedSlot& slot, const SlotAssignment& assignment);

        /// Post-lock dedup: a locked slot can hold an item the allocator also
        /// placed in another (unlocked) slot this frame. Clears duplicate names,
        /// PREFERRING to keep the locked occurrence so a lower-index unlocked
        /// duplicate can't evict locked content. Caller must hold m_mutex.
        /// Also refills a slot it empties with the item the allocator wanted
        /// in a locked slot (shown nowhere else), and releases the emptied
        /// slot's lock. Not const: it may unlock.
        /// A locked key that already showed the item last run (its incumbent)
        /// beats any other copy, locked or not: the other copy is the item
        /// arriving somewhere it was not, and letting a lower index win evicted
        /// the incumbent -- two changes for none. The refilled slot is LOCKED
        /// (0.23.37): an unlocked refill changed again on the next run, 0.1-0.7 s
        /// later (2026-10-11 08:56:21.327, 09:20:33.462).
        void DedupePreferLocked(SlotAssignments& result, const SlotAssignments& wanted);

        /// 0.24.42: in a fight, a key that changes this run (not by an upsert)
        /// to an item whose answer another key shows, or that repeats an
        /// override's or, at the fight's start, any key's unchanged
        /// (core/CombatUpsert.h OneAnswerChecks), takes the best one that
        /// does not (core/CombatUpsert.h PickOneAnswerRefill). Before the
        /// upsert. Caller holds m_mutex.
        void ApplyOneAnswerRefills(SlotAssignments& result, const SlotAssignments& wanted, const RunContext& run,
            std::chrono::steady_clock::time_point now);

        /// The config line's skip clause: "spacing skipped at X" or "spacing skip off".
        static std::string SkipSpacingText(const SlotLockConfig& config);

        /// Combat upsert (core/CombatUpsert.h), after dedup: a combat-locked
        /// key open to it takes a challenger whose score beats the key's own
        /// item by fCombatChallengerMargin -- any challenger, on a key whose
        /// item's need is covered (RunContext::needCovered) -- once it has been
        /// wanted for fCombatWantedSec. Challengers: the memoryless page's
        /// ordinary picks (the allocator's page without it) that no key shows,
        /// not equipped, nor gone from a key in the last few seconds, on a key
        /// whose class they fit. At most one per run,
        /// kCombatUpsertPageSpacingMs apart. The new item is locked like any
        /// other. Caller holds m_mutex.
        void ApplyCombatUpserts(SlotAssignments& result, const SlotAssignments& wanted, const RunContext& run,
            std::chrono::steady_clock::time_point now);

        /// How long an item that left a key stays out of the challengers:
        /// max(fCombatUpsertCooldownSec, kCombatUpsertPageSpacingMs). Caller
        /// holds m_mutex.
        [[nodiscard]] double UpsertRecentMs() const;
    };

}  // namespace Huginn::Slot
