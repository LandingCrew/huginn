#include "SlotLocker.h"
#include "override/OverrideConditions.h"
#include "SlotClassifier.h"
#include "SlotClassCap.h"
#include "effect/EffectCatalog.h"
#include "core/CombatLock.h"
#include "core/ChallengerRule.h"
#include "core/ChoiceBeliefs.h"
#include "core/CombatUpsert.h"
#include "core/DedupRules.h"
#include "core/HeldRefresh.h"
#include "core/UndoSettle.h"
#include "core/StackIdentity.h"
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <spdlog/spdlog.h>

namespace Huginn::Slot
{
    static_assert(Telemetry::SLOT_CHURN_SLOTS == MAX_SLOTS_PER_PAGE,
        "SoakMetrics' per-slot churn history must cover every slot on a page");

    namespace
    {
        // Truncate the registry-string borrow when an assignment enters
        // cross-tick storage: the embedded candidate's name is a string_view
        // into registry-owned strings, which registry reconcile/swap-pop can
        // invalidate between pipeline runs (the moved last entry relocates
        // too, not just the removed one). Every reader of locked-slot content
        // (ApplyLocks re-emission, ToSlotContent, DeriveExplanationLabel,
        // WheelerBackend, IntuitionMenu::BuildSlotDetail) uses the owned
        // SlotAssignment::name or POD candidate fields, so the view must stay
        // empty while stored here — never read candidate name from a
        // LockedSlot.
        void TruncateCandidateViews(SlotAssignment& stored) noexcept
        {
            if (stored.candidate) {
                Candidate::GetBase(stored.candidate->candidate).name = {};
            }
        }

        // A held key's fresh numbers (core/HeldRefresh.h): the scored row for
        // the same form and stack (data + utility + score), else the item's
        // current pre-filter data (data only -- the filters and the scorer
        // drop the potion just drunk: cooldown, full health), else -- for an
        // override key -- the override's own candidate. Keeps the key's type,
        // name and seat.
        void RefreshHeld(SlotAssignment& held,
            const std::vector<Core::ItemKey>& scoredKeys, std::span<const Scoring::ScoredCandidate> scored,
            const SlotLocker::RunContext& run, const Override::OverrideCollection& overrides)
        {
            if (held.IsEmpty() || !held.candidate) {
                return;
            }
            const auto storedReason = Candidate::GetBase(held.candidate->candidate).overrideReason;
            const Candidate::CandidateVariant* overrideCurrent = nullptr;
            if (held.IsOverride()) {
                for (const auto& ovr : overrides.activeOverrides) {
                    if (ovr.candidate && Candidate::GetFormID(*ovr.candidate) == held.formID &&
                        Candidate::GetUniqueID(*ovr.candidate) == held.uniqueID) {
                        overrideCurrent = &*ovr.candidate;
                        break;
                    }
                }
            }
            std::optional<Candidate::CandidateVariant> current;
            if (run.lookupItem) {
                current = run.lookupItem(held.formID, held.uniqueID);
            }
            std::optional<Core::ItemKey> currentKey;
            if (current) {
                currentKey = Core::ItemKey{ Candidate::GetFormID(*current), Candidate::GetUniqueID(*current), false };
            }
            const auto plan = Core::PlanHeldRefresh(held.formID, held.uniqueID, held.IsPinned(),
                scoredKeys, currentKey, held.IsOverride(), overrideCurrent != nullptr);
            if (plan.useOverride) {
                held.candidate->candidate = *overrideCurrent;
            } else if (plan.scoredIndex && *plan.scoredIndex < scored.size()) {
                const auto& sc = scored[*plan.scoredIndex];
                if (plan.refreshRow) {
                    held.candidate = sc;   // the whole row: data, parts and explanation (R8.4: the
                                           // assignment no longer copies the old utility out)
                } else {
                    held.candidate->candidate = sc.candidate;   // data only (a Remembrance-only row)
                }
                if (plan.refreshScore) {
                    held.score = sc.SlotScore();
                }
            } else if (plan.useCurrent) {
                held.candidate->candidate = std::move(*current);
            }
            // Only OverrideManager's candidates carry the reason; a held
            // override refreshed from anything else must not lose its label.
            auto& base = Candidate::GetBase(held.candidate->candidate);
            if (plan.keepOverrideReason && base.overrideReason == Context::ContextReason::None) {
                base.overrideReason = storedReason;
            }
            // The explanation's reason (R8.3) is this run's, like the score:
            // a key not refreshed from a ranked row this run (a Remembrance-only
            // row, the pre-filter data, an override's candidate, or nothing)
            // has none, so the label and UpdateContextReason cannot read the
            // situation of the tick it was locked on.
            if (!plan.refreshRow) {
                held.candidate->explainedReason = Context::ContextReason::None;
            }
        }

        // The steady clock in ms, for core::CombatUpsertMemory (one clock, any epoch).
        [[nodiscard]] double SteadyMs(std::chrono::steady_clock::time_point t) noexcept
        {
            return std::chrono::duration<double, std::milli>(t.time_since_epoch()).count();
        }

        [[nodiscard]] bool SameItem(const SlotAssignment& a, const SlotAssignment& b) noexcept
        {
            if (a.IsEmpty() || b.IsEmpty()) {
                return a.IsEmpty() == b.IsEmpty();
            }
            return a.formID == b.formID && a.uniqueID == b.uniqueID;
        }
    }

    SlotLocker& SlotLocker::GetSingleton()
    {
        static SlotLocker instance;
        return instance;
    }

    // =========================================================================
    // CONFIGURATION
    // =========================================================================

    void SlotLocker::SetConfig(const SlotLockConfig& config)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_config = config;
        spdlog::info("[SlotLocker] Config updated: lockDuration={:.0f}ms, minDuration={:.0f}ms, "
                     "lockOnFill={}, overridesBreakLock={}, immediateBreakPriority={}, combatLock={}, combatUpsert={}",
            m_config.lockDurationMs,
            m_config.minLockDurationMs,
            m_config.lockOnFill,
            m_config.overridesBreakLock,
            m_config.immediateBreakPriority,
            m_config.combatLockDurationMs < 0.0f ? std::string("freeze")
                : m_config.combatLockDurationMs == 0.0f ? std::string("normal lock")
                : std::format("{:.0f}ms", m_config.combatLockDurationMs),
            m_config.combatChallengerMargin >= 0.0f
                ? std::format("a lead of {:.2f}, wanted {:.1f}s, {:.0f}s per key, {}",
                      m_config.combatChallengerMargin, m_config.combatWantedSec, m_config.combatUpsertCooldownSec,
                      SkipSpacingText(m_config))
                : std::string("off"));
    }

    // =========================================================================
    // MAIN API
    // =========================================================================

    bool SlotLocker::Update(float deltaMs)
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        // Decay lock timers for all slots
        bool anyExpired = false;
        const auto now = std::chrono::steady_clock::now();
        for (auto& slot : m_lockedSlots) {
            if (slot.isLocked && slot.combatLock && !slot.minAgeWakeDone &&
                std::chrono::duration<float, std::milli>(now - slot.lockedAt).count() >= m_config.minLockDurationMs) {
                slot.minAgeWakeDone = true;
                anyExpired = true;   // one run: a waiting override may take the key now
            }
            if (slot.isLocked && !slot.frozen && slot.remainingMs > 0.0f) {
                slot.remainingMs -= deltaMs;

                if (slot.remainingMs <= 0.0f) {
                    slot.isLocked = false;
                    slot.remainingMs = 0.0f;
                    slot.releaseCause = Telemetry::SlotChange::Expired;
                    anyExpired = true;
                    if (slot.settling) {
                        // The undo settle is over: the next run fills the key
                        // once, against state that has caught up, and locks it.
                        slot.settling = false;
                        slot.lockNextFill = true;
                        spdlog::debug("[SlotLocker] Undo settle over for slot with FormID {:08X}: next fill locks",
                            slot.assignment.formID);
                    } else {
                        spdlog::debug("[SlotLocker] Lock expired for slot with FormID {:08X}",
                            slot.assignment.formID);
                    }
                }
            }
        }
        return anyExpired;
    }

    SlotLockConfig SlotLocker::GetConfig() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_config;
    }

    bool SlotLocker::SetInCombat(bool inCombat)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (inCombat == m_inCombat) {
            return false;
        }
        m_inCombat = inCombat;
        m_wantedClock.Clear();   // 0.24.29: the wanted clock is per fight
        m_fightStartMs = std::numeric_limits<double>::quiet_NaN();   // 0.24.42: and the refill's fight age
        for (auto& s : m_oneAnswerStaysLogged) s.clear();
        m_upsertWakeMs.store(std::numeric_limits<double>::infinity(), std::memory_order_relaxed);   // and its wake
        if (inCombat) {
            // Every key on a normal lock becomes combat-locked on the item it
            // holds (core::ConvertsAtCombatOnset). Left on its timer, it ran
            // out 1-3 s into the fight and the key was refilled (2026-10-11
            // 12:40:04, 12:59:32, 13:01:02, 13:18:46). Override and Remembrance
            // keys keep their own rules; an undo settle ends on its own time;
            // a Sticky activation lock keeps its 10 s (its item may be the
            // potion just drunk to the last, which nothing would free later).
            // Unlocked keys are locked by the sweep at the end of ApplyLocks.
            //
            // A wildcard is not converted: it is released, so the fight-start
            // re-score (which places no wildcard in combat) gives the key a
            // ranked item. Converting it held an exploration pick -- a dagger
            // on a mage's page -- for the whole fight (2026-10-12 08:56:04).
            // Whatever the combat setting: even with fCombatLockDurationMs = 0
            // a wildcard has no business on a key once the fight starts.
            const auto d = Core::EffectiveLockDuration(true, m_config.lockDurationMs, m_config.combatLockDurationMs);
            size_t converted = 0;
            size_t released = 0;
            bool wildcardShown = false;
            for (size_t i = 0; i < m_lockedSlots.size(); ++i) {
                auto& slot = m_lockedSlots[i];
                wildcardShown = wildcardShown || (!slot.shownEmpty && slot.shownWildcard);
                const auto action = Core::DecideCombatOnset(slot.isLocked, slot.combatLock,
                    slot.assignment.IsPinned(), slot.settling, slot.isActivationLock, slot.assignment.IsEmpty(),
                    slot.assignment.IsWildcard());
                if (action == Core::CombatOnsetAction::Release) {
                    spdlog::debug("[SlotLocker] Slot {} lock released at combat onset: '{}' is a wildcard",
                        i, slot.assignment.name);
                    slot.isLocked = false;
                    slot.remainingMs = 0.0f;
                    slot.releaseCause = Telemetry::SlotChange::Expired;
                    ++released;
                    continue;
                }
                if (action != Core::CombatOnsetAction::Convert || !d.combat) {
                    continue;
                }
                // lockedAt stays: the lock's age still counts toward
                // fMinLockDurationMs.
                slot.combatLock = true;
                slot.frozen = d.frozen;
                slot.remainingMs = d.ms;
                slot.totalDurationMs = d.ms;
                slot.minAgeWakeDone = false;
                ++converted;
            }
            spdlog::debug("[SlotLocker] Combat: keys lock {} while it lasts; {} running lock(s) now combat locks, "
                "{} wildcard lock(s) released",
                m_config.combatLockDurationMs < 0.0f ? std::string("until it ends")
                : std::format("for {:.0f}ms", m_config.combatLockDurationMs), converted, released);
            // A wildcard on screen, locked or not, is replaced by the next run:
            // make sure there is one.
            return released > 0 || wildcardShown;
        }
        // Combat over: no re-shuffle on the last kill. Each combat lock falls
        // back to the normal timer counted from now (or what it had left, if
        // shorter), and is a normal lock from here on. The next fight's first
        // upsert need not wait out this one's page spacing.
        m_upsertMemory.EndFight();
        bool released = false;
        size_t converted = 0;
        for (auto& slot : m_lockedSlots) {
            if (!slot.combatLock) continue;
            if (slot.isLocked) {
                const float left = Core::RemainingAfterCombat(slot.remainingMs, slot.frozen, m_config.lockDurationMs);
                if (left > 0.0f) {
                    slot.remainingMs = left;
                    slot.totalDurationMs = left;
                    ++converted;
                } else {
                    slot.isLocked = false;
                    slot.remainingMs = 0.0f;
                    slot.releaseCause = Telemetry::SlotChange::Expired;
                    released = true;
                }
            }
            slot.combatLock = false;
            slot.frozen = false;
        }
        spdlog::debug("[SlotLocker] Combat over: {} combat lock(s) now run the normal {:.0f}ms timer",
            converted, m_config.lockDurationMs);
        return released;
    }

    bool SlotLocker::IsInCombat() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_inCombat;
    }

    void SlotLocker::RestartLocks()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_wheelClosedAt = std::chrono::steady_clock::now();
        const auto d = Core::EffectiveLockDuration(m_inCombat, m_config.lockDurationMs, m_config.combatLockDurationMs);
        for (auto& slot : m_lockedSlots) {
            if (!slot.isLocked || slot.frozen || slot.isActivationLock || slot.settling) continue;
            const float full = slot.combatLock ? d.ms : m_config.lockDurationMs;
            if (slot.remainingMs < full) {
                slot.remainingMs = full;
                slot.totalDurationMs = full;
            }
        }
    }

    void SlotLocker::LockNow(LockedSlot& slot, const SlotAssignment& assignment)
    {
        // A wildcard never takes the combat lock (core::LockForFill).
        const auto d = Core::LockForFill(m_inCombat, assignment.IsWildcard(), m_config.lockDurationMs,
            m_config.combatLockDurationMs);
        slot.assignment = assignment;
        TruncateCandidateViews(slot.assignment);
        if (!Core::LockingEnabled(d)) {
            return;
        }
        slot.remainingMs = d.ms;
        slot.totalDurationMs = d.ms;
        slot.isLocked = true;
        slot.isActivationLock = false;
        slot.combatLock = d.combat;
        slot.frozen = d.frozen;
        slot.lockedAt = std::chrono::steady_clock::now();
        slot.minAgeWakeDone = false;
        slot.settling = false;
        slot.lockNextFill = false;
    }

    SlotAssignments SlotLocker::ApplyLocks(
        const SlotAssignments& newAssignments,
        const Override::OverrideCollection& overrides,
        std::span<const Scoring::ScoredCandidate> scored,
        const RunContext& run)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto lockSpec = Core::EffectiveLockDuration(m_inCombat, m_config.lockDurationMs, m_config.combatLockDurationMs);
        std::vector<Core::ItemKey> scoredKeys;
        scoredKeys.reserve(scored.size());
        for (const auto& sc : scored) {
            scoredKeys.push_back({ sc.GetFormID(), sc.GetUniqueID(), sc.isRememberedOnly });
        }


        SlotAssignments result;
        std::array<Telemetry::SlotChangeEvent, MAX_SLOTS> changes{};
        size_t changeCount = 0;
        result.reserve(newAssignments.size());

        // A locked item this page can no longer show (RunContext::unshowable:
        // a uid-less weapon while Wheeler drives the page). The allocation
        // already left it out; the lock is all that keeps it on the key, as a
        // blank wheel tile. Taken before every other rule, combat lock
        // included, so this run fills the key.
        if (run.unshowable) {
            for (size_t i = 0; i < std::min(newAssignments.size(), MAX_SLOTS); ++i) {
                auto& slot = m_lockedSlots[i];
                if (!slot.isLocked || slot.assignment.IsEmpty() || !run.unshowable(slot.assignment)) {
                    continue;
                }
                spdlog::debug("[SlotLocker] Slot {} lock released: '{}' ({:08X}) cannot be shown on this page's wheel",
                    i, slot.assignment.name, slot.assignment.formID);
                slot.isLocked = false;
                slot.remainingMs = 0.0f;
                slot.combatLock = false;
                slot.frozen = false;
                slot.settling = false;
                slot.isActivationLock = false;
                slot.releaseCause = Telemetry::SlotChange::Unshowable;
            }
        }

        // A combat-locked key whose item stopped being usable without an
        // inventory event: a spell or shout no longer known, or an item now
        // equipped with no Remembrance hold on the key (pressed into an empty
        // hand, or equipped from the inventory) -- the frozen key would show
        // it for the rest of the fight. Released to normal fill; the sweep at
        // the end re-locks whatever the key shows next.
        if (m_inCombat && run.probeItem) {
            for (size_t i = 0; i < std::min(newAssignments.size(), MAX_SLOTS); ++i) {
                auto& slot = m_lockedSlots[i];
                if (!slot.isLocked || !slot.combatLock || slot.assignment.IsEmpty() || slot.assignment.formID == 0) {
                    continue;
                }
                auto state = run.probeItem(slot.assignment.formID, slot.assignment.uniqueID);
                // Gone only if this run did not score it either: a spell the
                // game call misses (a racial power, say) but the generator still
                // produces is plainly known, and releasing it would re-lock the
                // same spell every run.
                if (state.gone) {
                    for (const auto& sc : scored) {
                        if (sc.GetFormID() == slot.assignment.formID) {
                            state.gone = false;
                            break;
                        }
                    }
                }
                const auto release = Core::DecideCombatLockItemRelease(state.gone, state.equipped,
                    slot.assignment.IsPinned(), SameItem(newAssignments[i], slot.assignment));
                if (release == Core::CombatLockItemRelease::None) continue;
                spdlog::debug("[SlotLocker] Slot {} combat lock released: '{}' {}", i, slot.assignment.name,
                    release == Core::CombatLockItemRelease::Gone ? "is no longer known" : "is equipped");
                slot.isLocked = false;
                slot.remainingMs = 0.0f;
                slot.combatLock = false;
                slot.frozen = false;
                slot.releaseCause = Telemetry::SlotChange::Used;
            }
        }

        // An override showing an item in one slot releases any OTHER slot
        // still locked on that item, in the same pass. Otherwise the lock
        // keeps the old copy up, dedup clears one of the two, and the potion
        // bounced between them four times a second (2026-09-27 19:03:07). The
        // allocator never places an override's item twice; only a lock can.
        // A remembered item likewise: the thing you just took off belongs
        // under the key you pressed, not under a lock somewhere else.
        // And an item SEATING moved (SlotAssignment::seatMoved): a home-key
        // return swaps the gap-filler out of the returner's key, and the
        // gap-filler, there under three seconds, was nearly always still
        // locked -- the returner showed on the wrong key first, and the swap
        // landed a lock later, three visible changes for one (LoreRim
        // 2026-10-06 20:47:10, 20:50:17). Not for the hold's own moves: those
        // wait out the lock as before.
        //
        // A seating move releases only if the item will SHOW at its
        // destination: that slot is unlocked, or its own lock is letting go
        // in this pass too (a swap, a chain). Into a slot still locked on
        // something else, releasing would hide the item until that lock ran
        // out (code review of #179); the old slot keeps showing it instead.
        const size_t n = std::min(newAssignments.size(), MAX_SLOTS);
        std::array<size_t, MAX_SLOTS> dest{};
        dest.fill(SIZE_MAX);
        for (size_t j = 0; j < n; ++j) {
            const auto& held = m_lockedSlots[j];
            if (!held.isLocked || held.assignment.IsEmpty()) continue;
            for (size_t i = 0; i < n; ++i) {
                const auto& ovr = newAssignments[i];
                if (i != j && (ovr.IsPinned() || ovr.seatMoved) && ovr.formID == held.assignment.formID &&
                    ovr.uniqueID == held.assignment.uniqueID) {
                    // Under a combat lock an item does not move between keys:
                    // a home-key return or re-seat waits for combat to end
                    // (2026-10-11: 15 of 55 fast changes in two fights were
                    // these moves). An override or Remembrance still moves it.
                    if (!ovr.IsPinned() && held.combatLock && m_inCombat) {
                        break;
                    }
                    dest[j] = i;
                    break;
                }
            }
        }
        // A pinned destination shows the item only if its own lock lets go for
        // it this run (a combat-locked key refuses a Remembrance hold for
        // another key, or a non-urgent override before fMinLockDurationMs).
        // Releasing the source toward one that holds left the item shown on
        // no key at all.
        for (size_t j = 0; j < n; ++j) {
            const size_t i = dest[j];
            if (i == SIZE_MAX || !newAssignments[i].IsPinned() || !m_lockedSlots[i].isLocked) continue;
            const bool pressed = i < run.remembranceOnPressedKey.size() && run.remembranceOnPressedKey[i];
            if (ShouldBreakLock(m_lockedSlots[i], newAssignments[i], overrides, pressed) == BreakReason::None &&
                !SameItem(m_lockedSlots[i].assignment, newAssignments[i])) {
                dest[j] = SIZE_MAX;
            }
        }
        for (bool changed = true; changed;) {
            changed = false;
            for (size_t j = 0; j < n; ++j) {
                const size_t i = dest[j];
                if (i == SIZE_MAX || newAssignments[i].IsPinned()) continue;
                if (m_lockedSlots[i].isLocked && dest[i] == SIZE_MAX) {
                    dest[j] = SIZE_MAX;
                    changed = true;
                }
            }
        }
        for (size_t j = 0; j < n; ++j) {
            const size_t i = dest[j];
            if (i == SIZE_MAX) continue;
            auto& held = m_lockedSlots[j];
            const auto& ovr = newAssignments[i];
            const auto cause = ovr.IsOverride()   ? Telemetry::SlotChange::Override
                             : ovr.IsRemembered() ? Telemetry::SlotChange::Remembrance
                                                  : Telemetry::SlotChange::Seated;
            spdlog::debug("[SlotLocker] Slot {} lock released: its item moved to {} slot {}",
                j, Telemetry::SlotChangeName(cause), i);
            held.isLocked = false;
            held.remainingMs = 0.0f;
            held.settling = false;
            held.releaseCause = cause;
        }

        for (size_t i = 0; i < newAssignments.size() && i < MAX_SLOTS; ++i) {
            const auto& newAssign = newAssignments[i];
            auto& lockedSlot = m_lockedSlots[i];

            if (lockedSlot.isLocked) {
                // Slot is currently locked - check if lock should break
                const auto why = ShouldBreakLock(lockedSlot, newAssign, overrides,
                    i < run.remembranceOnPressedKey.size() && run.remembranceOnPressedKey[i]);
                if (why != BreakReason::None) {
                    // Named for what actually let go. This line said "override"
                    // for every break that was not a timer, so a Remembrance
                    // hold taking its key read as an override breaking an
                    // unrelated key's lock (2026-10-11 08:57:37.747, slot 3).
                    const char* whyName = "expired";
                    switch (why) {
                    case BreakReason::Expired:
                        lockedSlot.releaseCause = Telemetry::SlotChange::Expired;
                        break;
                    case BreakReason::Override:
                        lockedSlot.releaseCause = Telemetry::SlotChange::Override;
                        whyName = "override on this key";
                        break;
                    case BreakReason::Remembrance:
                        lockedSlot.releaseCause = Telemetry::SlotChange::Remembrance;
                        whyName = "Remembrance";
                        break;
                    case BreakReason::PinnedEnded:
                        lockedSlot.releaseCause = Telemetry::SlotChange::Expired;
                        whyName = "its override or Remembrance ended";
                        break;
                    case BreakReason::Restyle:
                        // Same item, no longer (or now) an override /
                        // Remembrance item: the run takes the new assignment
                        // and the combat sweep below re-locks it as that.
                        whyName = "same item, override/Remembrance state changed";
                        break;
                    case BreakReason::None:
                        break;
                    }
                    spdlog::debug("[SlotLocker] Slot {} lock broken (was {:08X}): {}",
                        i, lockedSlot.assignment.formID, whyName);
                    lockedSlot.isLocked = false;
                    lockedSlot.remainingMs = 0.0f;
                    lockedSlot.combatLock = false;
                    lockedSlot.frozen = false;
                    lockedSlot.settling = false;
                    // Fall through to consider new assignment
                } else {
                    // Keep the locked ITEM, with this run's numbers: the stored
                    // candidate carries the stack count, charge and ammo count
                    // the widget shows, frozen at lock time (core/HeldRefresh.h).
                    SlotAssignment held = lockedSlot.assignment;
                    RefreshHeld(held, scoredKeys, scored, run, overrides);
                    lockedSlot.assignment = held;
                    TruncateCandidateViews(lockedSlot.assignment);
                    // Update FormID history for confirmed detection (locked path)
                    lockedSlot.previousFormID = held.formID;
                    lockedSlot.hadContent = !held.IsEmpty();

                    result.push_back(std::move(held));
                    continue;
                }
            }

            // No active lock (or lock was just broken) - process new assignment.
            // The first fill after an undo settle locks even if it is the same
            // item (core/UndoSettle.h): one change after an undo, then a lock.
            const bool afterSettle = std::exchange(lockedSlot.lockNextFill, false);
            // A wildcard fill takes the normal lock even in combat.
            const auto fillSpec = Core::LockForFill(m_inCombat, newAssign.IsWildcard(), m_config.lockDurationMs,
                m_config.combatLockDurationMs);
            if (Core::LockThisFill(ShouldLock(lockedSlot.assignment, newAssign), afterSettle,
                    newAssign.IsEmpty(), Core::LockingEnabled(fillSpec))) {
                // Lock the new assignment
                LockNow(lockedSlot, newAssign);
                if (fillSpec.frozen) {
                    spdlog::debug("[SlotLocker] Slot {} locked until combat ends: {} ({:08X})",
                        i, newAssign.name, newAssign.formID);
                } else {
                    spdlog::debug("[SlotLocker] Slot {} locked for {:.0f}ms: {} ({:08X})",
                        i, fillSpec.ms, newAssign.name, newAssign.formID);
                }
            } else {
                // No lock needed - just track the assignment for comparison next frame
                lockedSlot.assignment = newAssign;
                TruncateCandidateViews(lockedSlot.assignment);
            }

            // Update FormID history for confirmed detection
            lockedSlot.previousFormID = lockedSlot.assignment.formID;
            lockedSlot.hadContent = !lockedSlot.assignment.IsEmpty();

            result.push_back(newAssign);
        }

        // Which slots had content going into dedup, so a slot dedup empties
        // can be told apart from one the allocator left empty.
        std::array<bool, MAX_SLOTS> filledBeforeDedup{};
        for (size_t i = 0; i < result.size() && i < MAX_SLOTS; ++i) {
            filledBeforeDedup[i] = !result[i].IsEmpty();
        }

        // Locks can reintroduce an item the allocator placed in another slot —
        // dedup here (where lock state is known) so locked content always wins.
        DedupePreferLocked(result, newAssignments);

        // Combat upsert: the one way a better score takes a combat-locked key,
        // measured against the item on the key (core/CombatUpsert.h).
        const auto runNow = run.now == std::chrono::steady_clock::time_point{}
            ? std::chrono::steady_clock::now() : run.now;
        if (m_inCombat) {
            ApplyOneAnswerRefills(result, newAssignments, run, runNow);
            ApplyCombatUpserts(result, newAssignments, run, runNow);
        }

        // Combat sweep: in combat every key that shows an item is locked under
        // the combat setting -- the ones that entered combat unlocked (a lock
        // that ran out while the hold kept the item), a dedup refill, anything
        // the paths above left unlocked. Otherwise such a key stays open to
        // every challenger for the whole fight. Empty keys stay unlocked and
        // fill normally.
        // Not a wildcard (core::CombatSweepLocks): none is placed in combat,
        // and one that got through must not hold its key all fight.
        if (m_inCombat && lockSpec.combat) {
            for (size_t i = 0; i < result.size() && i < MAX_SLOTS; ++i) {
                auto& slot = m_lockedSlots[i];
                if (!Core::CombatSweepLocks(result[i].IsEmpty(), slot.isLocked, result[i].IsWildcard())) continue;
                LockNow(slot, result[i]);
                slot.previousFormID = slot.assignment.formID;
                slot.hadContent = true;
                spdlog::debug("[SlotLocker] Slot {} combat-locked {}: {}", i,
                    lockSpec.frozen ? std::string("until combat ends") : std::format("for {:.0f}ms", lockSpec.ms),
                    result[i].name);
            }
        }

        // Churn: compare what is shown now against what was shown last run.
        m_upsertMemory.Prune(SteadyMs(runNow), UpsertRecentMs());
        for (size_t i = 0; i < result.size() && i < MAX_SLOTS; ++i) {
            const auto& shown = result[i];
            auto& slot = m_lockedSlots[i];
            const bool nowEmpty = shown.IsEmpty();
            const bool changed = nowEmpty != slot.shownEmpty ||
                (!nowEmpty && (shown.formID != slot.shownFormID || shown.uniqueID != slot.shownUniqueID));
            // Counted only when the player could SEE it: the slot emptied or
            // filled, or the name on it changed. Two forms with one name -- the
            // per-hand Unarmed pseudo-items, a stack swapped for its twin --
            // read 'Unarmed' -> 'Unarmed' and were counted as churn. The identity
            // is still recorded below, so the next real change compares right.
            const bool visible = nowEmpty != slot.shownEmpty ||
                (!nowEmpty && shown.name != slot.shownName);

            // 0.24.61: the item the effect repeat discount asks for on this
            // key, remembered while the allocation keeps asking for it (the
            // lock may show the old item for a while), forgotten when it asks
            // for something else.
            if (i < newAssignments.size()) {
                const auto& raw = newAssignments[i];
                if (!raw.IsEmpty() && raw.effectRepeat) {
                    slot.effectFormID = raw.formID;
                    slot.effectUniqueID = raw.uniqueID;
                } else if (raw.IsEmpty() || raw.formID != slot.effectFormID || raw.uniqueID != slot.effectUniqueID) {
                    slot.effectFormID = 0;
                    slot.effectUniqueID = 0;
                }
            }
            const bool byEffect = slot.effectFormID != 0 && !nowEmpty && shown.formID == slot.effectFormID &&
                                  shown.uniqueID == slot.effectUniqueID;

            if (changed && visible && !m_churnBaseline) {
                const auto cause = Telemetry::ClassifySlotChange(slot.shownEmpty, nowEmpty,
                    filledBeforeDedup[i] && nowEmpty, shown.IsOverride(),
                    shown.IsWildcard() || slot.shownWildcard, slot.releaseCause,
                    shown.IsRemembered() || slot.shownRemembered, byEffect);
                if (byEffect) {
                    slot.effectFormID = 0;   // counted once
                    slot.effectUniqueID = 0;
                }

                // The item that left: no combat-upsert challenger for a while
                // (core::CombatUpsertMemory). A page switch is not a departure.
                // 0.24.29: an upsert's departure is like any other (no ban for
                // the fight); this used to mark it so, overriding the upsert
                // path's own note.
                if (!slot.shownEmpty && cause != Telemetry::SlotChange::Page) {
                    m_upsertMemory.NoteLeft({ slot.shownFormID, slot.shownUniqueID, slot.shownName },
                        SteadyMs(runNow));
                }

                // Challenger ratio, for the changes a margin would govern.
                // On scores (any sign): the incumbent's is empty when it is
                // no longer a candidate -- no score value stands for "gone".
                auto ratio = Telemetry::ChallengerRatio::NotApplicable;
                auto dsd = Core::Challenger::DeltaSdBucket::Count;
                bool underLine = false;
                std::optional<Core::SlotScore> incumbentScore;
                std::optional<double> sigmaDelta;
                if (!scored.empty() &&
                    (cause == Telemetry::SlotChange::Expired || cause == Telemetry::SlotChange::Unheld ||
                     cause == Telemetry::SlotChange::EffectRepeat)) {
                    const Scoring::ScoredCandidate* incumbentRow = nullptr;
                    const Scoring::ScoredCandidate* shownRow = nullptr;
                    for (const auto& sc : scored) {
                        if (!incumbentRow && sc.GetFormID() == slot.shownFormID && sc.GetUniqueID() == slot.shownUniqueID) {
                            incumbentRow = &sc;
                        }
                        if (!shownRow && sc.GetFormID() == shown.formID && sc.GetUniqueID() == shown.uniqueID) {
                            shownRow = &sc;
                        }
                    }
                    if (incumbentRow) {
                        incumbentScore = incumbentRow->SlotScore();
                    }
                    ratio = Telemetry::BucketChallengerRatio(shown.score, incumbentScore);
                    // R9: sigma_Delta of the pair, read from this run's
                    // beliefs (both rows of one table, as the hold read it).
                    if (incumbentRow && shownRow && incumbentRow->choice.beliefs &&
                        incumbentRow->choice.beliefs == shownRow->choice.beliefs) {
                        const double sd = Core::Challenger::SigmaDelta(incumbentRow->choice.beliefs->DeltaVar(
                            shownRow->choice.beliefRow, incumbentRow->choice.beliefRow));
                        if (sd == sd) sigmaDelta = sd;
                    }
                    dsd = Core::Challenger::BucketDeltaSd(shown.score, incumbentScore, sigmaDelta);
                    underLine = Core::Challenger::UnderLine(shown.score, incumbentScore, sigmaDelta,
                        run.challengerMinGap, run.challengerZ);
                }
                // Tenure: how long the item being replaced was on the slot.
                float tenureSec = -1.0f;
                if (!slot.shownEmpty && slot.shownSince != std::chrono::steady_clock::time_point{}) {
                    tenureSec = std::chrono::duration<float>(runNow - slot.shownSince).count();
                }
                // R9: a bounce -- the slot goes back to what it showed before
                // the item now leaving, which had been there under 10 s.
                const bool bounce = cause != Telemetry::SlotChange::Page && !nowEmpty && !slot.prevName.empty() &&
                                    shown.name == slot.prevName && tenureSec >= 0.0f &&
                                    tenureSec < Telemetry::SLOT_BOUNCE_SEC;
                changes[changeCount++] = { i, cause, ratio, tenureSec, dsd, underLine, bounce };

                const std::string_view from = slot.shownEmpty ? std::string_view{} : std::string_view{ slot.shownName };
                const std::string_view to = nowEmpty ? std::string_view{} : std::string_view{ shown.name };
                if (ratio == Telemetry::ChallengerRatio::NotApplicable) {
                    spdlog::debug("[SlotChurn] Slot {}: '{}' -> '{}' ({})", i, from, to,
                        Telemetry::SlotChangeName(cause));
                } else if (!incumbentScore) {
                    spdlog::debug("[SlotChurn] Slot {}: '{}' -> '{}' ({}, s={:+.3f}, incumbent gone)",
                        i, from, to, Telemetry::SlotChangeName(cause), shown.score);
                } else {
                    // The difference is the log of the old ratio: exp() of it
                    // is always positive, whatever the scores' signs. R9: and
                    // in sigma_Delta units, with the rule's verdict.
                    const double delta = shown.score - *incumbentScore;
                    spdlog::debug("[SlotChurn] Slot {}: '{}' -> '{}' ({}, s={:+.3f} vs {:+.3f}, {:+.3f} = x{:.2f}{})",
                        i, from, to, Telemetry::SlotChangeName(cause), shown.score, *incumbentScore, delta,
                        std::exp(delta),
                        sigmaDelta ? std::format(", sd {:.3f} = {:.2f} sd{}", *sigmaDelta,
                                         *sigmaDelta > 0.0 ? delta / *sigmaDelta : 0.0, underLine ? ", under the line" : "")
                                   : std::string{});
                }
            }
            // The key's age restarts on what the player can SEE change -- a
            // same-name swap keeps it, a page switch or the baseline fill
            // after a load starts it.
            if (visible) {
                slot.prevName = slot.shownEmpty ? std::string{} : slot.shownName;
                slot.shownSince = runNow;
            }
            if (changed || visible) {
                slot.shownEmpty = nowEmpty;
                slot.shownWildcard = !nowEmpty && shown.IsWildcard();
                slot.shownRemembered = !nowEmpty && shown.IsRemembered();
                slot.shownFormID = nowEmpty ? 0 : shown.formID;
                slot.shownUniqueID = nowEmpty ? 0 : shown.uniqueID;
                slot.shownName = nowEmpty ? std::string{} : shown.name;
            }

            // A held lock means the next change is not "because the lock let
            // go" -- it has to let go again first. A page switch explains one
            // run only: everything on the new page arrives in that run.
            //
            // Used, Override and Remembrance are one-run causes too. A slot that stays
            // unlocked showing the same item -- a potion with count left, an
            // override that handed back the same form, or any slot with
            // locking disabled -- never relocks, so without this the event
            // would take the credit for whatever re-rank moves the slot
            // minutes later, and keep that change out of the ratio. What is
            // left afterwards is an unheld slot: Expired if locking is on
            // (its lock is gone, however it went), Unheld if it is off.
            if (slot.isLocked || slot.releaseCause == Telemetry::SlotChange::Page) {
                slot.releaseCause = Telemetry::SlotChange::Unheld;
            } else if (slot.releaseCause == Telemetry::SlotChange::Used ||
                       slot.releaseCause == Telemetry::SlotChange::Override ||
                       slot.releaseCause == Telemetry::SlotChange::Remembrance ||
                       slot.releaseCause == Telemetry::SlotChange::Seated ||
                       slot.releaseCause == Telemetry::SlotChange::Unshowable) {
                slot.releaseCause = m_config.lockDurationMs > 0.0f
                    ? Telemetry::SlotChange::Expired : Telemetry::SlotChange::Unheld;
            }
        }
        m_churnBaseline = false;

        // Under m_mutex, which is safe: SoakMetrics takes only its own mutex
        // and never calls back into the locker. The real clock, even when a
        // test steps RunContext::now: the burst window must stay monotonic.
        Telemetry::SoakMetrics::GetSingleton().RecordSlotChanges(
            std::span{ changes.data(), changeCount }, std::chrono::steady_clock::now());

        return result;
    }

    // =========================================================================
    // MANUAL LOCK CONTROL
    // =========================================================================

    void SlotLocker::LockSlotForActivation(size_t slotIndex)
    {
        if (slotIndex >= MAX_SLOTS) {
            spdlog::warn("[SlotLocker] LockSlotForActivation: index {} out of range", slotIndex);
            return;
        }

        std::lock_guard<std::mutex> lock(m_mutex);
        auto& slot = m_lockedSlots[slotIndex];
        slot.remainingMs = ACTIVATION_LOCK_MS;
        slot.totalDurationMs = ACTIVATION_LOCK_MS;
        slot.isLocked = true;
        slot.isActivationLock = true;
        slot.combatLock = false;
        slot.frozen = false;
        slot.lockedAt = std::chrono::steady_clock::now();
        slot.minAgeWakeDone = false;
        slot.settling = false;
        slot.lockNextFill = false;

        spdlog::info("[SlotLocker] Slot {} activation-locked for {:.0f}ms (Sticky policy)",
            slotIndex, ACTIVATION_LOCK_MS);
    }

    void SlotLocker::UnlockSlot(size_t slotIndex)
    {
        if (slotIndex >= MAX_SLOTS) {
            spdlog::warn("[SlotLocker] UnlockSlot: index {} out of range", slotIndex);
            return;
        }

        std::lock_guard<std::mutex> lock(m_mutex);
        auto& slot = m_lockedSlots[slotIndex];
        if (slot.isLocked) {
            spdlog::debug("[SlotLocker] Slot {} manually unlocked (was {:08X})",
                slotIndex, slot.assignment.formID);
            slot.isLocked = false;
            slot.remainingMs = 0.0f;
            slot.combatLock = false;
            slot.frozen = false;
            slot.settling = false;
        }
    }

    void SlotLocker::RekeyStack(RE::FormID formID, uint16_t newUniqueID)
    {
        if (formID == 0 || newUniqueID == 0) {
            return;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        for (size_t i = 0; i < MAX_SLOTS; ++i) {
            auto& slot = m_lockedSlots[i];
            if (!slot.assignment.IsEmpty() && Core::RekeyedUniqueID(slot.assignment.formID,
                    slot.assignment.uniqueID, formID, newUniqueID) != slot.assignment.uniqueID) {
                slot.assignment.uniqueID = newUniqueID;
                if (slot.assignment.candidate) {
                    Candidate::GetBase(slot.assignment.candidate->candidate).uniqueID = newUniqueID;
                }
                spdlog::debug("[SlotLocker] Slot {} keeps '{}': {:08X} uid0 -> uid{} ({})", i,
                    slot.assignment.name, formID, newUniqueID, slot.isLocked ? "lock kept" : "unlocked");
            }
            if (!slot.shownEmpty) {
                slot.shownUniqueID = Core::RekeyedUniqueID(slot.shownFormID, slot.shownUniqueID, formID, newUniqueID);
            }
        }
    }

    void SlotLocker::UnlockAll()
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        for (size_t i = 0; i < MAX_SLOTS; ++i) {
            auto& slot = m_lockedSlots[i];
            if (slot.isLocked) {
                slot.isLocked = false;
                slot.remainingMs = 0.0f;
            }
            slot.combatLock = false;
            slot.frozen = false;
            slot.settling = false;
            slot.lockNextFill = false;
            // Key i of the new page is another key: the old page's presses
            // and upserts say nothing about it.
            slot.lastUpsertAt = {};
            slot.lastPressAt = {};
            slot.pressHoldMs = 0.0f;
            // Every slot, locked or not: the whole page's content is about to
            // be replaced, and the player asked for that. Only caller is
            // SlotAllocator::SetCurrentPage.
            slot.releaseCause = Telemetry::SlotChange::Page;
        }
        spdlog::debug("[SlotLocker] All slots unlocked");
    }

    void SlotLocker::SettleAfterUndo(size_t slotIndex, RE::FormID formID, float settleMs, float repeatWindowMs)
    {
        if (slotIndex >= MAX_SLOTS || formID == 0) {
            return;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        auto& slot = m_lockedSlots[slotIndex];
        const auto now = std::chrono::steady_clock::now();
        Core::UndoSettleStartInput in;
        in.settling = slot.isLocked && slot.settling;
        in.repeatOfSettled = slot.lastSettleFormID == formID &&
            slot.lastSettleAt != std::chrono::steady_clock::time_point{} &&
            std::chrono::duration<float, std::milli>(now - slot.lastSettleAt).count() < repeatWindowMs;
        // Shown, and the stored assignment is that item: the hold re-emits it.
        in.showsUndone = !slot.shownEmpty && slot.shownFormID == formID && slot.assignment.formID == formID;
        in.lockedOnUndone = slot.isLocked && slot.assignment.formID == formID;
        in.activationLockOnUndone = in.lockedOnUndone && slot.isActivationLock;
        switch (Core::DecideUndoSettleStart(in)) {
        case Core::UndoSettleStart::None:
            return;
        case Core::UndoSettleStart::Release:
            spdlog::debug("[SlotLocker] Slot {} unlocked after a Swap Back undo (was {:08X})",
                slotIndex, slot.assignment.formID);
            slot.isLocked = false;
            slot.remainingMs = 0.0f;
            slot.isActivationLock = false;
            slot.combatLock = false;
            slot.frozen = false;
            slot.settling = false;
            return;
        case Core::UndoSettleStart::Hold:
            break;
        }
        if (!(settleMs > 0.0f)) {
            // No settle time: the old release, the key follows the allocator.
            slot.isLocked = false;
            slot.remainingMs = 0.0f;
            slot.isActivationLock = false;
            slot.combatLock = false;
            slot.frozen = false;
            slot.settling = false;
            return;
        }
        // The hold has ended, so the item is an ordinary one now: the next run
        // shows it without the "Swap Back" label, as the release did.
        if (slot.assignment.IsRemembered()) {
            slot.assignment.type = AssignmentType::Normal;
        }
        slot.assignment.seatMoved = false;
        slot.remainingMs = settleMs;
        slot.totalDurationMs = settleMs;
        slot.isLocked = true;
        slot.isActivationLock = false;
        slot.combatLock = false;
        slot.frozen = false;
        slot.lockedAt = now;
        slot.minAgeWakeDone = false;
        slot.settling = true;
        slot.lockNextFill = false;
        slot.lastSettleFormID = formID;
        slot.lastSettleAt = now;
        spdlog::debug("[SlotLocker] Slot {} settles {:.0f}ms after a Swap Back undo: keeps '{}', then fills once and locks",
            slotIndex, settleMs, slot.assignment.name);
    }

    void SlotLocker::NoteKeyPress(size_t slotIndex, float holdMs)
    {
        if (slotIndex >= MAX_SLOTS) {
            return;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        auto& slot = m_lockedSlots[slotIndex];
        slot.lastPressAt = std::chrono::steady_clock::now();
        slot.pressHoldMs = std::max(holdMs, static_cast<float>(Core::kCombatUpsertPressFloorMs));
    }

    double SlotLocker::UpsertRecentMs() const
    {
        // "Recently" = the per-key cooldown, never under the page spacing (a
        // cooldown of 0 must not let a departed item straight back).
        return std::max(static_cast<double>(m_config.combatUpsertCooldownSec) * 1000.0,
            Core::kCombatUpsertPageSpacingMs);
    }

    namespace
    {
        // 0.24.42: what the item on a key is for (core/CombatUpsert.h AnswerOf).
        // Gear -- a weapon or staff, ammo, apparel, a torch -- says how, not
        // what, enchanted or not: a fire blade's damage_health_fire would
        // block every fire spell. A pinned item this run did not rank (a
        // Remembrance-only row; an override the allocator gave no terms) has
        // none: its largest specific effect in cap(i) instead (AnswerOfCap).
        // Two repeats got past an override key on 2026-11-29: Healing Touch
        // beside the follower-heal override's Healing Hands, and a second
        // magicka potion beside Critical Magicka's.
        int AnswerOfAssignment(const SlotAssignment& a)
        {
            if (a.IsEmpty() || !a.candidate) return Core::kNoAnswer;
            const auto& item = a.candidate->candidate;
            if (std::holds_alternative<Candidate::WeaponCandidate>(item) ||
                std::holds_alternative<Candidate::AmmoCandidate>(item) ||
                std::holds_alternative<Candidate::ApparelCandidate>(item) ||
                std::holds_alternative<Candidate::TorchCandidate>(item)) {
                return Core::kNoAnswer;
            }
            int answer = Core::AnswerOf(a.candidate->choice.top);
            if (answer == Core::kNoAnswer && (a.IsPinned() || a.candidate->isRememberedOnly)) {
                auto& catalog = Effect::EffectCatalog::GetSingleton();
                if (catalog.Ready() && a.formID != 0) {
                    if (const auto* entry = catalog.FindOrMapId(a.formID)) answer = Core::AnswerOfCap(entry->cap);
                }
            }
            // Cast at someone else: another answer (Core::AnswerAtOthers).
            if (answer != Core::kNoAnswer &&
                SlotClassifier::SubjectOf(*a.candidate).facets.Has(Core::Facets::F::TargetsOthers)) {
                answer = Core::AnswerAtOthers(answer);
            }
            return answer;
        }

        // 0.24.68: the slot class an assignment counts against for the class
        // cap (SlotClassCap::ClassOf, as the page fill counts it); -1 for an
        // empty key or one with no candidate.
        int CapClassOf(const SlotAssignment& a)
        {
            if (a.IsEmpty() || !a.candidate) return -1;
            return static_cast<int>(SlotClassCap::ClassOf(*a.candidate));
        }
    }

    void SlotLocker::ApplyOneAnswerRefills(SlotAssignments& result, const SlotAssignments& wanted,
        const RunContext& run, std::chrono::steady_clock::time_point now)
    {
        const size_t n = std::min(result.size(), MAX_SLOTS);
        // Nothing shown yet (the first run after a load): no key changes its item.
        bool anyShown = false;
        for (size_t i = 0; i < n && !anyShown; ++i) anyShown = !m_lockedSlots[i].shownEmpty;
        if (!anyShown) return;
        const double nowMs = SteadyMs(now);
        // The fight's first run here (SetInCombat clears it): its age starts.
        const bool fightStart = std::isnan(m_fightStartMs);
        if (fightStart) m_fightStartMs = nowMs;
        std::vector<int> keyAnswers(n, Core::kNoAnswer);
        for (size_t k = 0; k < n; ++k) keyAnswers[k] = AnswerOfAssignment(result[k]);
        // The keys checked: ordinary ones with an answer that change this run,
        // repeat an override's answer (every run while they do), or, on the
        // fight's first run, repeat any key's (carried into the fight); the
        // ones already shown settle first (Core::OneAnswerChecks). Not every
        // run against any key: answers read from the top terms move, and two
        // frost spells read as one for a moment. Not: an override or Remembrance item
        // (placed on purpose); a page the player just switched to
        // (UnlockAll); a key an override or a Remembrance hold is waiting for
        // (it takes the key soon).
        std::vector<bool> eligible(n, false), changed(n, false), isOverride(n, false);
        std::vector<double> scores(n, 0.0);
        for (size_t i = 0; i < n; ++i) {
            const auto& a = result[i];
            const auto& slot = m_lockedSlots[i];
            scores[i] = a.score;
            isOverride[i] = a.IsOverride();
            changed[i] = slot.shownEmpty || slot.shownFormID != a.formID || slot.shownUniqueID != a.uniqueID;
            eligible[i] = a.type == AssignmentType::Normal &&
                slot.releaseCause != Telemetry::SlotChange::Page &&
                !(i < wanted.size() && wanted[i].IsPinned()) &&
                !(i < run.remembranceHoldOnKey.size() && run.remembranceHoldOnKey[i]);
        }
        const auto changing = Core::OneAnswerChecks(keyAnswers, eligible, changed, scores, isOverride, fightStart);
        if (changing.empty()) return;
        // A checked key counts against the others only once it is settled, in
        // that order: of two keys with one answer the first keeps its item, and
        // the other takes something else or, when nothing fits, keeps its own
        // beside it.
        for (const size_t i : changing) keyAnswers[i] = Core::kNoAnswer;

        const SlotAssignments& source = run.haveMemorylessPage ? run.memorylessPage : wanted;
        const double recentMs = UpsertRecentMs();
        // Wanted for fCombatWantedSec, or for the whole fight while it is
        // younger: the clock starts over at each onset, and on 2026-11-29 three
        // refills right at a fight's start found nothing old enough.
        const double wantMs = std::clamp(nowMs - m_fightStartMs, 0.0,
            static_cast<double>(m_config.combatWantedSec) * 1000.0);
        for (const size_t i : changing) {
            keyAnswers[i] = AnswerOfAssignment(result[i]);
            if (!Core::AnsweredOnAnotherKey(keyAnswers, i, keyAnswers[i])) continue;
            size_t other = 0;
            while (other < n && (other == i || keyAnswers[other] != keyAnswers[i])) ++other;
            // The floor: the page's weakest ordinary item on another key.
            Core::SlotScore floor = std::numeric_limits<Core::SlotScore>::infinity();
            for (size_t k = 0; k < n; ++k) {
                if (k != i && result[k].type == AssignmentType::Normal && std::isfinite(result[k].score)) {
                    floor = std::min(floor, result[k].score);
                }
            }
            if (!std::isfinite(floor)) floor = -std::numeric_limits<Core::SlotScore>::infinity();
            // The options: the source page's ordinary picks on no key, not
            // equipped (the locker cannot see bSkipEquipped), not just off a
            // key, wanted for fCombatWantedSec as a challenger is (not a
            // flicker), and fitting this key's class.
            std::vector<const SlotAssignment*> pool;
            std::vector<Core::RefillOption> options;
            // Why nothing fit, for the line below.
            size_t seen = 0, taken = 0, tooNew = 0, wrongClass = 0;
            for (size_t j = 0; j < std::min(source.size(), MAX_SLOTS); ++j) {
                const auto& c = source[j];
                if (c.type != AssignmentType::Normal || !c.candidate || !std::isfinite(c.score)) continue;
                if (Candidate::GetBase(c.candidate->candidate).isEquipped) continue;
                ++seen;
                const Core::UpsertItem item{ c.formID, c.uniqueID, c.name };
                // On a key now, or on one going into this run: an item an
                // override, a hold's end or dedup took off a key this run is
                // noted in m_upsertMemory only later in the run, and must not
                // jump to another key in the same run.
                bool onAKey = false;
                for (size_t k = 0; k < n && !onAKey; ++k) {
                    onAKey = (!result[k].IsEmpty() && item.Same(result[k].formID, result[k].uniqueID, result[k].name)) ||
                             (!m_lockedSlots[k].shownEmpty &&
                              item.Same(m_lockedSlots[k].shownFormID, m_lockedSlots[k].shownUniqueID, m_lockedSlots[k].shownName));
                }
                if (onAKey || m_upsertMemory.Excluded(c.formID, c.uniqueID, c.name, nowMs, recentMs)) {
                    ++taken;
                    continue;
                }
                // Not on the clock (it reads -1): wanted for 0 ms. The fight's
                // first run finds the clock empty (cleared at onset, noted
                // only after this), and every option failed a 0 s wait
                // (2026-11-30 16:02:34, 16:06:07).
                if (std::max(0.0, m_wantedClock.ForMs(c.formID, c.uniqueID, c.name, nowMs)) < wantMs) {
                    ++tooNew;
                    continue;
                }
                if (!SlotClassifier::Matches(*c.candidate, result[i].classification)) {
                    ++wrongClass;
                    continue;
                }
                pool.push_back(&c);
                options.push_back({ c.score, AnswerOfAssignment(c) });
            }
            const auto pick = Core::PickOneAnswerRefill(keyAnswers, i, options, floor);
            const auto answerName = Core::AnswerName(keyAnswers[i]);
            if (!pick) {
                // Once per item, answer and other key: a repeat of an
                // override is checked every run.
                auto sig = std::format("{:08X}:{}:{}:{}", result[i].formID, result[i].uniqueID, keyAnswers[i], other);
                if (sig == m_oneAnswerStaysLogged[i]) continue;
                m_oneAnswerStaysLogged[i] = std::move(sig);
                size_t underFloor = 0, repeats = 0;
                for (const auto& o : options) {
                    if (o.score < floor) ++underFloor;
                    else if (Core::AnsweredOnAnotherKey(keyAnswers, i, o.answer)) ++repeats;
                }
                spdlog::debug("[SlotLocker] Slot {} one answer per page: '{}' stays ({} is on slot {} too; of {} on the page "
                              "{} on a key or just off one, {} wanted < {:.1f}s, {} another class, {} under the floor {:+.3f}, "
                              "{} repeat an answer)",
                    i, result[i].name, answerName, other, seen, taken, tooNew, wantMs / 1000.0, wrongClass,
                    underFloor, floor, repeats);
                continue;
            }
            SlotAssignment next = *pool[*pick];
            next.slotIndex = i;
            next.classification = result[i].classification;
            next.seatMoved = false;
            spdlog::info("[SlotLocker] Slot {} one answer per page: '{}' -> '{}' (s={:+.3f} vs {:+.3f}; {} is on slot {})",
                i, result[i].name, next.name, next.score, result[i].score, answerName, other);
            result[i] = next;
            m_oneAnswerStaysLogged[i].clear();
            keyAnswers[i] = AnswerOfAssignment(result[i]);
            auto& slot = m_lockedSlots[i];
            if (slot.isLocked) {
                LockNow(slot, result[i]);
            } else {
                slot.assignment = result[i];
                TruncateCandidateViews(slot.assignment);
            }
            slot.previousFormID = slot.assignment.formID;
            slot.hadContent = true;
        }
    }

    std::string SlotLocker::SkipSpacingText(const SlotLockConfig& config)
    {
        const double skip = Core::SkipSpacingLead(config.combatUpsertSkipSpacingLead, config.combatChallengerMargin);
        return skip > 0.0 ? std::format("spacing skipped at {:.2f}", skip) : std::string("spacing skip off");
    }

    void SlotLocker::ApplyCombatUpserts(SlotAssignments& result, const SlotAssignments& wanted, const RunContext& run,
        std::chrono::steady_clock::time_point now)
    {
        const double nowMs = SteadyMs(now);
        const size_t n = std::min(result.size(), MAX_SLOTS);
        // 0.24.29: the challengers -- the source page's ordinary picks that no
        // key shows (the same item by form and stack, or by name, as dedup
        // compares) -- and how long each has been one (fCombatWantedSec),
        // noted on every run in combat before any early return, so the clock
        // does not skip the runs that change nothing. An item on a key is not
        // on the clock: when it leaves the key, its wait starts then.
        const SlotAssignments& source = run.haveMemorylessPage ? run.memorylessPage : wanted;
        auto onAKey = [&](const SlotAssignment& c) {
            const Core::UpsertItem item{ c.formID, c.uniqueID, c.name };
            for (size_t i = 0; i < n; ++i) {
                if (!result[i].IsEmpty() && item.Same(result[i].formID, result[i].uniqueID, result[i].name)) return true;
            }
            return false;
        };
        std::vector<const SlotAssignment*> wantedNow;
        std::vector<Core::UpsertItem> wantedItems;
        for (size_t j = 0; j < std::min(source.size(), MAX_SLOTS); ++j) {
            const auto& c = source[j];
            if (c.type != AssignmentType::Normal || !c.candidate || !std::isfinite(c.score)) continue;
            // The locker cannot see bSkipEquipped (as the dedup refill): an
            // equipped item would show on a key configured to exclude it.
            if (Candidate::GetBase(c.candidate->candidate).isEquipped) continue;
            if (onAKey(c)) continue;
            wantedNow.push_back(&c);
            wantedItems.push_back({ c.formID, c.uniqueID, c.name });
        }
        // Time the game was suspended (alt-tab, the console) does not count.
        if (run.suspendedMs > m_lastSuspendedMs) m_wantedClock.Skip(run.suspendedMs - m_lastSuspendedMs);
        m_lastSuspendedMs = run.suspendedMs;
        m_wantedClock.Note(wantedItems, nowMs);

        const double recentMs = UpsertRecentMs();
        const double wantMs = static_cast<double>(m_config.combatWantedSec) * 1000.0;
        constexpr double kNever = -std::numeric_limits<double>::infinity();
        // 0.24.29 (review of PR #254): when the pipeline must run again for a
        // waiting challenger (CombatUpsertWakeDue, PipelineCoordinator::
        // NeedsForcedRun). The wanted clock moves only on a run, and once the
        // fight's element is held a quiet fight hash-skips its runs, so a
        // challenger whose wait matured sat on the memoryless page until some
        // unrelated change -- the dead keys this upsert exists to fix. Set on
        // every return below: the earliest time after this run at which a
        // challenger's time gates all open. `keysOpenAtMs`: when a key may
        // first take it (-inf: one may now, or this run did not look).
        // 0.24.29: one line -- the challenger's score must beat the key's item
        // by fCombatChallengerMargin; below 0 the upsert is off.
        const double margin = static_cast<double>(m_config.combatChallengerMargin);
        // 0.24.41: a lead this wide does not wait out the page's spacing (0 = off).
        const double skipLead = Core::SkipSpacingLead(m_config.combatUpsertSkipSpacingLead, margin);
        const bool pageOpen = m_upsertMemory.PageOpen(nowMs, Core::kCombatUpsertPageSpacingMs);
        // ... and comes at least kCombatUpsertSkipFloorMs after the last change.
        const bool skipOpen = skipLead > 0.0 && m_upsertMemory.PageOpen(nowMs, Core::kCombatUpsertSkipFloorMs);

        const auto scheduleWake = [&](double keysOpenAtMs) {
            const double pageOpenAt = m_upsertMemory.PageOpenAtMs(Core::kCombatUpsertPageSpacingMs);
            const double skipOpenAt = m_upsertMemory.PageOpenAtMs(Core::kCombatUpsertSkipFloorMs);
            const double wheelOpenAt = m_wheelClosedAt == std::chrono::steady_clock::time_point{} ? kNever
                : SteadyMs(m_wheelClosedAt) + Core::WheelCloseHoldMs(run.pressGraceMs);
            std::vector<double> openAt;
            openAt.reserve(wantedNow.size() * 2);
            for (const SlotAssignment* c : wantedNow) {
                const double forMs = m_wantedClock.ForMs(c->formID, c->uniqueID, c->name, nowMs);
                const double maturesAt = nowMs - forMs + wantMs;
                const double excludedUntil = m_upsertMemory.ExcludedUntilMs(c->formID, c->uniqueID, c->name, recentMs);
                openAt.push_back(Core::UpsertOpenAtMs(maturesAt, excludedUntil, pageOpenAt, wheelOpenAt, keysOpenAtMs));
                // 0.24.41: inside the spacing a challenger is also judged when
                // its own gates and the skip's floor open -- a big lead may land then.
                if (skipLead > 0.0) {
                    openAt.push_back(Core::UpsertOpenAtMs(maturesAt, excludedUntil, skipOpenAt, wheelOpenAt, keysOpenAtMs));
                }
            }
            m_upsertWakeMs.store(Core::NextUpsertWakeMs(openAt, nowMs), std::memory_order_relaxed);
        };

        if (!(margin >= 0.0)) {
            m_upsertWakeMs.store(std::numeric_limits<double>::infinity(), std::memory_order_relaxed);
            return;
        }
        // One upsert per page per run, kCombatUpsertPageSpacingMs apart --
        // unless (0.24.41) a lead of skipLead may land inside it (planned below).
        if (!pageOpen && !skipOpen) {
            scheduleWake(kNever);
            return;
        }
        const auto sinceMs = [now](std::chrono::steady_clock::time_point t) -> double {
            return t == std::chrono::steady_clock::time_point{} ? -1.0
                : std::chrono::duration<double, std::milli>(now - t).count();
        };
        // Nor right after the Wheeler wheel closes: the widget is back and the
        // player reaches for a key (RestartLocks stamps the close).
        if (Core::WheelClosedRecently(sinceMs(m_wheelClosedAt), run.pressGraceMs)) {
            scheduleWake(kNever);
            return;
        }

        // One visible change per run: no upsert while any key of the page
        // changes this run (an override breaking its key, a Remembrance hold
        // arriving, a refill) -- checked here for the whole page, so the
        // per-key gate needs no "changing" case. It also closes the same-run cascade: an item can only leave
        // a key that changes, so the item an override just displaced is never
        // upserted onto another key in the run it left (verifier, PR #208).
        for (size_t i = 0; i < n; ++i) {
            const auto& slot = m_lockedSlots[i];
            const bool nowEmpty = result[i].IsEmpty();
            if (nowEmpty != slot.shownEmpty ||
                (!nowEmpty && (result[i].formID != slot.shownFormID || result[i].uniqueID != slot.shownUniqueID))) {
                // A ready challenger waits one run, not for the next change.
                scheduleWake(nowMs + 1.0);
                return;
            }
        }

        // Keys open to an upsert, with the score of the item ON the key: this
        // run's, when it was scored (RefreshHeld put it on the key), else the
        // last score the key had; and whether an active-buff filter dropped
        // that item this run (covered: no lead asked, core/CombatUpsert.h).
        std::vector<std::optional<Core::UpsertKey>> frozen(n);
        bool anyOpen = false;
        double keyWaitMs = std::numeric_limits<double>::infinity();   // the first key to open on time
        for (size_t i = 0; i < n; ++i) {
            const auto& shown = result[i];
            const auto& slot = m_lockedSlots[i];
            if (shown.IsEmpty()) continue;
            Core::CombatUpsertGateInput g;
            g.enabled = true;
            g.combatLocked = slot.isLocked && slot.combatLock;
            g.wheelOpen = run.wheelOpen;
            g.shownPinned = shown.IsPinned();
            // An override or hold waiting for this key (a non-urgent override
            // before fMinLockDurationMs) takes it soon: an upsert first would
            // be two changes, and LockNow would restart that wait.
            g.wantedPinned = i < wanted.size() && wanted[i].IsPinned();
            g.remembranceHold = i < run.remembranceHoldOnKey.size() && run.remembranceHoldOnKey[i];
            g.shownWildcard = shown.IsWildcard();
            g.graceMs = run.pressGraceMs;
            g.pressFloorMs = std::max(static_cast<double>(slot.pressHoldMs), Core::kCombatUpsertPressFloorMs);
            g.sincePressMs = sinceMs(slot.lastPressAt);
            g.sinceShownMs = sinceMs(slot.shownSince);
            g.cooldownMs = static_cast<double>(m_config.combatUpsertCooldownSec) * 1000.0;
            g.sinceUpsertMs = sinceMs(slot.lastUpsertAt);
            if (Core::DecideCombatUpsertGate(g) != Core::CombatUpsertGate::Open) {
                keyWaitMs = std::min(keyWaitMs, Core::CombatUpsertGateWaitMs(g));
                continue;
            }
            const bool covered = run.needCovered && run.needCovered(shown.formID, shown.uniqueID);
            if (!covered && !std::isfinite(shown.score)) {
                continue;
            }
            frozen[i] = Core::UpsertKey{ shown.score, covered };
            anyOpen = true;
        }
        if (!anyOpen) {
            scheduleWake(nowMs + keyWaitMs);   // +inf: no key opens on time alone
            return;
        }

        // Challengers: wanted for fCombatWantedSec, and not just off a key.
        std::vector<const SlotAssignment*> pool;
        std::vector<Core::SlotScore> scores;
        std::vector<double> wantedFor;
        for (const SlotAssignment* c : wantedNow) {
            // An item that left a key a moment ago does not come straight back
            // (UpsertRecentMs): that would be two changes on one want.
            if (m_upsertMemory.Excluded(c->formID, c->uniqueID, c->name, nowMs, recentMs)) continue;
            const double forMs = m_wantedClock.ForMs(c->formID, c->uniqueID, c->name, nowMs);
            if (forMs < wantMs) continue;   // a flicker, or too new
            pool.push_back(c);
            scores.push_back(c->score);
            wantedFor.push_back(forMs);
        }
        if (pool.empty()) {
            scheduleWake(kNever);
            return;
        }
        std::vector<std::vector<bool>> fits(n, std::vector<bool>(pool.size(), false));
        for (size_t k = 0; k < n; ++k) {
            if (!frozen[k]) continue;
            for (size_t c = 0; c < pool.size(); ++c) {
                fits[k][c] = SlotClassifier::Matches(*pool[c]->candidate, result[k].classification);
            }
        }

        // 0.24.42: what each item is for (core/CombatUpsert.h AnswerOf). No
        // challenger takes a key while another key shows its answer.
        std::vector<int> keyAnswers(n, Core::kNoAnswer);
        std::vector<int> challengerAnswers(pool.size(), Core::kNoAnswer);
        for (size_t k = 0; k < n; ++k) keyAnswers[k] = AnswerOfAssignment(result[k]);
        for (size_t c = 0; c < pool.size(); ++c) challengerAnswers[c] = AnswerOfAssignment(*pool[c]);

        // 0.24.68: the class cap, as the page fill weighs it (core/CombatUpsert.h
        // UpsertClassCap): on a Regular key both scores after the cap, every
        // key of the page counted. Before it, upserts put a poison or an oil
        // on all eight keys (2026-12-16 19:19-19:20).
        Core::UpsertClassCap classCap;
        {
            const auto& settings = SlotSettings::GetSingleton();
            classCap.discount = settings.ClassRepeatDiscount();
            classCap.freePerClass = settings.ClassFreeSlots();
        }
        if (classCap.Active()) {
            classCap.keyClasses.resize(n, -1);
            classCap.keyScores.resize(n, Core::kUnrankedScore);
            classCap.regular.resize(n, false);
            for (size_t k = 0; k < n; ++k) {
                classCap.keyClasses[k] = CapClassOf(result[k]);
                // An override, a Remembrance item and the wildcard are placed
                // before the hold judges anything, so they count ahead of every
                // held item of their class, whatever they score (Recount).
                classCap.keyScores[k] = result[k].IsPinned() || result[k].IsWildcard()
                    ? Core::kPinnedScore : result[k].score;
                classCap.regular[k] = result[k].classification == SlotClassification::Regular;
            }
            classCap.challengerClasses.resize(pool.size(), -1);
            for (size_t c = 0; c < pool.size(); ++c) classCap.challengerClasses[c] = CapClassOf(*pool[c]);
        }
        for (const auto& pick : Core::PlanCombatUpserts(frozen, scores, fits, margin, /*maxPicks=*/1,
                 /*requiredLead=*/pageOpen ? 0.0 : skipLead, keyAnswers, challengerAnswers, classCap)) {
            const size_t k = pick.key;
            auto& slot = m_lockedSlots[k];
            SlotAssignment next = *pool[pick.challenger];
            next.slotIndex = k;
            next.classification = result[k].classification;
            next.seatMoved = false;
            spdlog::info("[SlotLocker] Slot {} combat upsert: '{}' -> '{}' (s={:+.3f} vs {:+.3f}, {}, wanted {:.1f}s{}{})",
                k, result[k].name, next.name, next.score, result[k].score,
                pick.covered ? std::string("its need is covered") : std::format("lead {:+.3f} > {:.2f}", pick.lead, margin),
                wantedFor[pick.challenger] / 1000.0,
                pageOpen ? std::string() : std::format(", inside the page's spacing: lead >= {:.2f}", skipLead),
                pick.challengerCap != 0.0 || pick.keyCap != 0.0
                    ? std::format("; class cap {:+.3f} vs {:+.3f}", pick.challengerCap, pick.keyCap) : std::string());
            m_upsertMemory.NoteLeft({ result[k].formID, result[k].uniqueID, result[k].name }, nowMs);
            m_upsertMemory.NoteUpsert(nowMs);
            result[k] = next;
            // Combat-locked on the new item like any other key.
            LockNow(slot, result[k]);
            slot.previousFormID = slot.assignment.formID;
            slot.hadContent = true;
            slot.lastUpsertAt = now;
            slot.releaseCause = Telemetry::SlotChange::Upsert;
        }
        // After the picks: an upsert moved the page's spacing on.
        scheduleWake(kNever);
    }

    bool SlotLocker::CombatUpsertWakeDue(std::chrono::steady_clock::time_point now) const noexcept
    {
        return SteadyMs(now) >= m_upsertWakeMs.load(std::memory_order_relaxed);
    }

    // =========================================================================
    // QUERY METHODS
    // =========================================================================

    std::array<SlotLocker::SlotLockView, SlotLocker::MAX_SLOTS> SlotLocker::GetLockSnapshot() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        std::array<SlotLockView, MAX_SLOTS> snapshot;
        for (size_t i = 0; i < MAX_SLOTS; ++i) {
            const auto& slot = m_lockedSlots[i];
            snapshot[i] = SlotLockView{
                .isLocked = slot.isLocked,
                .remainingMs = slot.isLocked ? slot.remainingMs : 0.0f,
                .previousFormID = slot.previousFormID,
                .hadContent = slot.hadContent,
                .frozen = slot.isLocked && slot.frozen,
                .name = slot.assignment.name,
            };
        }
        return snapshot;
    }

    bool SlotLocker::IsSlotLocked(size_t slotIndex) const
    {
        if (slotIndex >= MAX_SLOTS) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lockedSlots[slotIndex].isLocked;
    }

    bool SlotLocker::WasConfirmed(size_t slotIndex, RE::FormID currentFormID) const
    {
        if (slotIndex >= MAX_SLOTS || currentFormID == 0) {
            return false;
        }

        std::lock_guard<std::mutex> lock(m_mutex);
        const auto& slot = m_lockedSlots[slotIndex];

        // Confirmed = had content before AND same FormID now
        return slot.hadContent && slot.previousFormID == currentFormID;
    }

    // =========================================================================
    // EVENT HANDLERS
    // =========================================================================

    void SlotLocker::OnItemUsed(RE::FormID formID, bool respectActivationLock, UseKind kind)
    {
        OnItemUsed(formID, 0, respectActivationLock, kind);
    }

    void SlotLocker::OnItemUsed(RE::FormID formID, uint16_t uniqueID, bool respectActivationLock, UseKind kind)
    {
        ReleaseOnItemEvent(formID, uniqueID, respectActivationLock, kind, /*exactStack=*/false);
    }

    void SlotLocker::OnStackDeparted(RE::FormID formID, uint16_t uniqueID)
    {
        ReleaseOnItemEvent(formID, uniqueID, /*respectActivationLock=*/false, UseKind::Gone, /*exactStack=*/true);
    }

    void SlotLocker::ReleaseOnItemEvent(RE::FormID formID, uint16_t uniqueID, bool respectActivationLock,
        UseKind kind, bool exactStack)
    {
        if (formID == 0) {
            return;
        }

        std::lock_guard<std::mutex> lock(m_mutex);

        // Find and unlock any slot containing this item
        for (size_t i = 0; i < MAX_SLOTS; ++i) {
            auto& slot = m_lockedSlots[i];
            // uniqueID 0 is "every stack of this form", which is both the old
            // behaviour and the right one for anything the player cannot tell
            // apart. A named stack matches only itself: evicting the tempered
            // dagger's twin because THIS one was sold is the mistake this
            // parameter exists to stop.
            // A departure (exactStack) names the stack even at uid 0: the
            // plain dagger sold, the tempered one kept (core::LockMatchesStack).
            const bool sameItem = Core::LockMatchesStack(slot.assignment.formID, slot.assignment.uniqueID,
                formID, uniqueID, exactStack);
            if (!sameItem) {
                continue;
            }
            if (!slot.isLocked) {
                // Nothing to break, but the item leaving is still why this
                // slot is about to change -- a lock that had already expired
                // would otherwise take the credit.
                slot.releaseCause = Telemetry::SlotChange::Used;
                continue;
            }
            // Preserve Sticky's deliberate 10s hold: the inventory delta-scan
            // path (respectActivationLock) must not evict a just-activated item
            // the instant it's consumed — that's exactly the case Sticky exists
            // for. It still expires on its own timer.
            if (respectActivationLock && slot.isActivationLock) {
                continue;
            }
            // A combat lock gives way only when the item is GONE: a potion with
            // more in the stack stays on its key for the rest of the fight.
            if (kind == UseKind::Used && slot.combatLock && m_inCombat) {
                continue;
            }
            // Nor does an undo settle: the item was just put back in hand
            // (Wheeler reports the activation as a use), which is the settle's
            // own case. Gone still frees it.
            if (kind == UseKind::Used && slot.settling) {
                continue;
            }
            spdlog::info("[SlotLocker] Slot {} unlocked - item {:08X}/uid{} was used",
                i, formID, slot.assignment.uniqueID);
            slot.isLocked = false;
            slot.remainingMs = 0.0f;
            slot.isActivationLock = false;
            slot.combatLock = false;
            slot.frozen = false;
            slot.settling = false;
            slot.releaseCause = Telemetry::SlotChange::Used;
            // Don't break - item might be in multiple slots (unlikely but safe)
        }
    }

    std::optional<SlotLocker::KeyAge> SlotLocker::GetKeyAge(size_t slotIndex) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (slotIndex >= MAX_SLOTS) return std::nullopt;
        const auto& slot = m_lockedSlots[slotIndex];
        if (slot.shownSince == std::chrono::steady_clock::time_point{}) return std::nullopt;
        return KeyAge{ std::chrono::duration<float>(std::chrono::steady_clock::now() - slot.shownSince).count(),
                       slot.prevName };
    }

    void SlotLocker::Reset()
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        // Whole-struct reset, deliberately. Clearing fields one by one leaked
        // isActivationLock, previousFormID and hadContent across a save load.
        //
        // That leak was LATENT, not a bug anyone could observe. OnItemUsed
        // guards on slot.isLocked && before it consults isActivationLock (:284),
        // and every path that re-sets isLocked writes the flag anyway (:117,
        // :157, :174); previousFormID/hadContent have one reader outside this
        // class (SlotUtils.h ComputeVisualStates), and PipelineCoordinator runs
        // ApplyLocks three lines upstream of it, which rewrites both for every
        // slot. Do not re-file this as a Confirmed-flash or stuck-lock defect
        // without re-checking those consumers first.
        //
        // Fixed regardless, because both safeties are arrangement rather than
        // construction: the "isActivationLock is only meaningful while isLocked"
        // invariant is unenforced, and previousFormID is safe only while every
        // reader sits downstream of ApplyLocks. Assigning a default-constructed
        // LockedSlot means a field added later cannot reintroduce the omission.
        for (auto& slot : m_lockedSlots) {
            slot = LockedSlot{};
        }
        m_churnBaseline = true;
        m_inCombat = false;
        m_wantedClock.Clear();
        m_upsertWakeMs.store(std::numeric_limits<double>::infinity(), std::memory_order_relaxed);
        m_upsertMemory.Clear();
        m_wheelClosedAt = {};
        spdlog::info("[SlotLocker] Reset complete");
    }

    // =========================================================================
    // INTERNAL HELPERS
    // =========================================================================

    bool SlotLocker::ShouldLock(
        const SlotAssignment& oldAssign,
        const SlotAssignment& newAssign) const
    {
        // Locking disabled if the duration in force is 0 (the combat lock can
        // be on while fLockDurationMs is 0)
        if (!Core::LockingEnabled(Core::EffectiveLockDuration(
                m_inCombat, m_config.lockDurationMs, m_config.combatLockDurationMs))) {
            return false;
        }

        // Never lock empty slots
        if (newAssign.IsEmpty()) {
            return false;
        }

        // Lock when slot fills from empty
        if (m_config.lockOnFill && oldAssign.IsEmpty() && !newAssign.IsEmpty()) {
            return true;
        }

        // Lock on any content change (if duration > 0, we lock all changes)
        if (oldAssign.formID != newAssign.formID && newAssign.formID != 0) {
            return true;
        }

        return false;
    }

    SlotLocker::BreakReason SlotLocker::ShouldBreakLock(
        const LockedSlot& lock,
        const SlotAssignment& newAssign,
        const Override::OverrideCollection& overrides,
        bool remembranceOnPressedKey) const
    {
        // The active override, if any, whose item this slot's new assignment
        // is. Only the override actually targeting THIS slot may break its
        // lock: match by FormID so a high-priority HP override can't break an
        // unrelated slot's lock (e.g., a BuffsAny slot whose new assignment
        // happens to be flagged Override on a different page layout).
        int overridePriority = -1;
        if (newAssign.type == AssignmentType::Override && overrides.HasActiveOverride()) {
            for (const auto& ovr : overrides.activeOverrides) {
                if (ovr.candidate && Candidate::GetFormID(*ovr.candidate) == newAssign.formID) {
                    overridePriority = std::max(overridePriority, ovr.priority);
                }
            }
        }

        // Under a combat lock: core/CombatLock.h decides. No challenger margin,
        // no timer for a freeze.
        if (lock.combatLock && m_inCombat) {
            Core::CombatLockBreakInput in;
            in.frozen = lock.frozen;
            in.remainingMs = lock.remainingMs;
            in.elapsedMs = std::chrono::duration<float, std::milli>(
                std::chrono::steady_clock::now() - lock.lockedAt).count();
            in.minLockMs = m_config.minLockDurationMs;
            in.overridesBreakLock = m_config.overridesBreakLock;
            in.immediateBreakPriority = m_config.immediateBreakPriority;
            in.newIsOverrideForThisKey = overridePriority >= 0;
            in.overridePriority = overridePriority;
            in.newIsRemembered = newAssign.IsRemembered();
            in.remembranceOnPressedKey = remembranceOnPressedKey;
            in.newSameItem = SameItem(newAssign, lock.assignment);
            in.lockedIsPinned = lock.assignment.IsPinned();
            in.newIsPinned = newAssign.IsPinned();
            switch (Core::DecideCombatLockBreak(in)) {
            case Core::CombatLockBreak::Hold:        return BreakReason::None;
            case Core::CombatLockBreak::Expired:     return BreakReason::Expired;
            case Core::CombatLockBreak::Override:    return BreakReason::Override;
            case Core::CombatLockBreak::Remembrance: return BreakReason::Remembrance;
            case Core::CombatLockBreak::PinnedEnded: return BreakReason::PinnedEnded;
            case Core::CombatLockBreak::Restyle:     return BreakReason::Restyle;
            }
            return BreakReason::None;
        }

        // Always break if lock timer expired
        if (lock.remainingMs <= 0.0f) {
            return BreakReason::Expired;
        }

        // HIGH-PRIORITY OVERRIDES bypass the minimum lock duration entirely.
        // Safety overrides (health potions, drowning) should never be delayed
        // by anti-flicker timers — the player needs them immediately.
        if (m_config.overridesBreakLock && overridePriority >= m_config.immediateBreakPriority) {
            return BreakReason::Override;
        }

        // A Remembrance hold is the player's own undo and may land on a key
        // other than the one pressed (sRemembranceTarget = Job): it takes the
        // key now, like an override, rather than after its lock runs out.
        if (newAssign.IsRemembered() && newAssign.formID != lock.assignment.formID) {
            return BreakReason::Remembrance;
        }

        // Keep the lock - let it expire naturally or be broken by:
        // 1. Timer expiration (checked at top of function)
        // 2. High-priority overrides (checked above, bypasses minLockDurationMs)
        // 3. OnItemUsed() callback when player uses the item
        // Note: We intentionally do NOT break when newAssign is empty - that's
        // the "context window" use case (e.g., surfacing while Waterbreathing is shown)
        // (fMinLockDurationMs gates nothing here any more than it did before:
        // below the immediate priority an override waits for the timer.)
        return BreakReason::None;
    }

    void SlotLocker::DedupePreferLocked(SlotAssignments& result, const SlotAssignments& wanted)
    {
        // `result` is built 1:1 per slot by ApplyLocks, so result[i] corresponds
        // to m_lockedSlots[i] (i == slotIndex). The index-parallel access below
        // relies on that invariant.

        // Who is cleared: core/DedupRules.h (pinned items never lose to a
        // non-pinned copy; a locked incumbent beats a newcomer; an unlocked
        // copy of a locked key's name goes; otherwise the first stays).
        std::vector<Core::DedupRow> rows(std::min(result.size(), MAX_SLOTS));
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto& a = result[i];
            const auto& slot = m_lockedSlots[i];
            rows[i].empty = a.IsEmpty();
            if (rows[i].empty) continue;
            rows[i].name = a.name;
            rows[i].pinned = a.IsPinned();
            rows[i].isOverride = a.IsOverride();
            rows[i].locked = slot.isLocked;
            rows[i].incumbent = slot.isLocked && !slot.shownEmpty &&
                slot.shownFormID == a.formID && slot.shownUniqueID == a.uniqueID;
        }
        const auto verdicts = Core::DedupDecide(rows);
        std::array<bool, MAX_SLOTS> cleared{};
        for (size_t i = 0; i < verdicts.size(); ++i) {
            if (verdicts[i] == Core::DedupClear::Keep) continue;
            auto& assignment = result[i];
            const char* why = "duplicate";
            switch (verdicts[i]) {
            case Core::DedupClear::PinnedDuplicate:    why = "second copy of a pinned item"; break;
            case Core::DedupClear::PinnedElsewhere:    why = "an override/Remembrance item shows it"; break;
            case Core::DedupClear::IncumbentElsewhere: why = "locked slot already showing it"; break;
            case Core::DedupClear::LockedElsewhere:    why = "unlocked, locked elsewhere"; break;
            default: break;
            }
            spdlog::debug("[SlotLocker] Post-lock dedup: clearing '{}' from slot {} ({})",
                assignment.name, assignment.slotIndex, why);
            assignment = SlotAssignment::Empty(assignment.slotIndex, assignment.classification);
            cleared[i] = true;
        }

        // Third pass: don't leave a hole. A duplicate exists because a lock
        // kept an item in one slot while the allocator moved it to another --
        // so the item the allocator WANTED in that locked slot is on screen
        // nowhere. Put it in the slot dedup just emptied. Before this the slot
        // stayed blank, and stayed LOCKED on an item it could not show, until
        // the other lock expired: slot 6 blank for 0.9 s at 2026-09-27
        // 19:42:21 while Minor Magicka, wanted in locked slot 3, was shown
        // nowhere (up to fLockDurationMs in general).
        std::set<std::string_view> shown;
        for (size_t i = 0; i < result.size() && i < MAX_SLOTS; ++i) {
            if (!result[i].IsEmpty()) shown.insert(result[i].name);
        }
        for (size_t j = 0; j < result.size() && j < MAX_SLOTS; ++j) {
            if (!cleared[j]) continue;

            // The cleared slot holds nothing: whatever its lock was holding,
            // it can no longer show it.
            auto& slotJ = m_lockedSlots[j];
            slotJ.isLocked = false;
            slotJ.remainingMs = 0.0f;
            slotJ.isActivationLock = false;
            slotJ.combatLock = false;
            slotJ.frozen = false;
            slotJ.settling = false;

            // The slot's OWN pick first: when the emptied slot is itself the
            // one whose lock kept the old copy, what the allocator wanted
            // there is the natural fill (slot 4 locked on a dagger the
            // allocator had moved to slot 0 -- it wanted Ale in 4, and 4
            // sat blank for half a second, 2026-09-27 20:55:36). Then items
            // other locks kept off screen -- never from a slot cleared in
            // this same pass, which holds nothing any more.
            for (size_t n = 0; n <= wanted.size() && n <= MAX_SLOTS; ++n) {
                const size_t i = (n == 0) ? j : n - 1;
                if (i >= wanted.size() || i >= MAX_SLOTS) continue;
                if (n > 0 && (i == j || !m_lockedSlots[i].isLocked || cleared[i])) continue;
                const auto& homeless = wanted[i];
                // Overrides, wildcards and remembered items were placed
                // deliberately; never moved.
                if (homeless.IsEmpty() || homeless.IsPinned() || homeless.IsWildcard() ||
                    !homeless.candidate || shown.contains(homeless.name)) {
                    continue;
                }
                // The locker cannot see bSkipEquipped, so never fill with an
                // equipped item: a slot configured to exclude it would show it.
                if (Candidate::GetBase(homeless.candidate->candidate).isEquipped) {
                    continue;
                }
                if (!SlotClassifier::Matches(*homeless.candidate, result[j].classification)) {
                    continue;
                }
                const auto classification = result[j].classification;
                result[j] = homeless;
                result[j].slotIndex = j;
                result[j].classification = classification;
                shown.insert(homeless.name);
                // Locked on what it now shows (0.23.37). Left unlocked, it
                // changed again on the next run, 0.1-0.7 s later (2026-10-11
                // 08:56:21.327 -> .995, 09:20:33.462 -> .570). The incumbent
                // rule above is what makes this safe: the next run re-shows the
                // fill through the lock, and an allocator copy of it elsewhere
                // loses to it instead of evicting it.
                LockNow(slotJ, result[j]);
                // Before 0.23.37 slotJ.assignment kept what the lock / allocator
                // gave slot j and the slot stayed unlocked: recording the fill
                // without a lock made the next run see the allocator's pick as
                // new content, lock it, and -- with j below i -- evict the
                // ORIGINAL lock (/code-review on #146). Locking the fill and
                // preferring the incumbent copy in dedup closes both.
                if (slotJ.shownName != homeless.name) {
                    if (i == j) {
                        spdlog::debug("[SlotLocker] Post-lock dedup: slot {} filled with its own pick '{}'", j, homeless.name);
                    } else {
                        spdlog::debug("[SlotLocker] Post-lock dedup: slot {} filled with '{}', which locked slot {} kept off screen",
                            j, homeless.name, i);
                    }
                }
                break;
            }
        }
    }

}  // namespace Huginn::Slot
