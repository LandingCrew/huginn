#pragma once

#include "LearningSettings.h"  // For LearningConfig
#include <chrono>
#include <functional>
#include <optional>
#include <string>

namespace Huginn::Learning
{
    // =========================================================================
    // EXTERNAL EQUIP LEARNER
    // =========================================================================
    // Turns an equip Huginn did not trigger -- the player's inventory,
    // favorites or magic menu, a vanilla hotkey, one of their own Wheeler
    // wheels -- into a player selection (SelectionTracker), provided there was
    // player input behind it (PlayerInputGate). A script's equip has none and
    // teaches nothing.
    //
    // Attribution uses PipelineStateCache to label how well Huginn was already
    // surfacing the item. The label feeds the soak telemetry (accept%, goal 1)
    // and the selection log. It is NOT a reward weight any more: a selection
    // teaches the same whatever device made it (one selection path,
    // 2026-10-02). The multipliers that used to scale these cases are gone.
    //
    // Cases:
    //   A: Not a candidate
    //   B-low: Low-rank candidate
    //   B-med: Mid-rank candidate
    //   C: High-rank, not displayed (near-miss)
    //   D: Displayed, page changed since snap
    //   E: Displayed, current page (Huginn already surfaced it)
    //
    // CASE D IS NARROWER THAN IT READS. PipelineStateCache only ever records
    // assignments for the page that was current when it snapshotted, so an item
    // displayed on some *other* page is not "displayed" as far as attribution is
    // concerned — it never enters the displayed set. What actually separates D
    // from E is comparing the snapshot's page against the LIVE page, so D fires
    // only when the player changed pages between the last pipeline run and the
    // equip. Reading the page from the cache instead of live would collapse D
    // into E permanently.
    // =========================================================================

    class ExternalEquipLearner
    {
    public:
        static ExternalEquipLearner& GetSingleton()
        {
            static ExternalEquipLearner instance;
            return instance;
        }

        // Called by ExternalEquipListener and SpellRegistry on external equip
        void OnExternalEquip(RE::FormID formID, const char* formType);

        /// R4: an armour equip Huginn did not make. Recorded in the selection
        /// log v3 (when player input is behind it), and, when it is enchanted
        /// gear put on through a menu, a [Reach] line and the heartbeat's reach
        /// split (0.23.39, ReachReporter). The learner, accept% and reachIns
        /// never see it. See ExternalEquipListener.
        void OnArmourEquip(RE::FormID formID);

        /// 0.24.63: a poison applied from a menu (MenuPoisonTracker: its count
        /// dropped with a menu open and a weapon in hand took it). No equip
        /// event exists for it, so `via` is the one read at the drop. Selected
        /// and confirmed at once, as an outside potion drink would be: the
        /// same context (the menu-open one), case, [Reach] line and learning.
        void OnMenuPoison(RE::FormID formID, std::string via);

        /// Replace the stored config snapshot (e.g., after INI hot-reload).
        void SetConfig(const LearningConfig& config) { m_config = config; }

        // Live queries this class needs but must not reach *up* for (critique
        // #10). Both are read at equip time, not snapshot time, and that is
        // load-bearing — see the note on Case D above. Wired once by the
        // composition root in Main.cpp, which is the only place that already
        // knows about SlotAllocator and WheelerClient.
        //
        // Left unwired, OnExternalEquip bails before doing anything — including
        // before recording soak telemetry, so a wiring fault can't be mistaken
        // for a recommendation hit. A misconfigured learner that stops learning
        // is recoverable; one silently attributing rewards against wrong page
        // state is not.
        struct Environment
        {
            std::function<size_t()> currentDisplayPage;
            // When the spell registry added a spell in play (0.23.45, the N
            // case); optional: unwired, a just-learned spell reads as A.
            std::function<std::optional<std::chrono::steady_clock::time_point>(RE::FormID)> spellLearnedAt;
        };

        // Validates immediately rather than waiting for an equip event that may
        // never arrive: a player who only uses Huginn's keys and wheel never
        // reaches this path, so it can stay silent for a whole session.
        void SetEnvironment(Environment env)
        {
            if (!env.currentDisplayPage) {
                logger::error("[ExternalEquipLearner] SetEnvironment incomplete "
                    "(currentDisplayPage unset) — external-equip learning will be suppressed"sv);
            }
            m_env = std::move(env);
        }

    private:
        ExternalEquipLearner() = default;
        ~ExternalEquipLearner() = default;
        ExternalEquipLearner(const ExternalEquipLearner&) = delete;
        ExternalEquipLearner& operator=(const ExternalEquipLearner&) = delete;

        // Config snapshot (updated via SetConfig on hot-reload)
        LearningConfig m_config;

        // Injected live queries — see SetEnvironment. Read unsynchronized from
        // the equip path, like m_config above. The writers: Main.cpp at load
        // (the main thread), and SettingsReloader on hot-reload, which
        // replaces m_config only and leaves m_env intact. The reload is not
        // pinned to the main thread: it runs on its caller's thread (the
        // console, or whichever thread dMenu's callback arrives on;
        // SettingsReloader.h) under UpdateHandler's mutex, which the equip
        // path does not take.
        Environment m_env;

        // Slot-relative thresholds: how many ranks past the display cutoff
        // determines the attribution case. E.g., with 5 display slots:
        //   rank 5-7 (overshoot 0-2) → Case C "near-miss" (high reward)
        //   rank 8-10 (overshoot 3-5) → Case B-med (medium reward)
        //   rank 11+ (overshoot 6+) → Case B-low (low reward)
        static constexpr size_t NEAR_MISS_SLOTS = 2;   // Within 2 ranks of display = near-miss
        static constexpr size_t FAR_MISS_SLOTS = 5;     // Within 5 ranks = mid, beyond = low

        // True once both live queries are wired. Warns once when they aren't;
        // checked before anything else so an unwired learner records no
        // telemetry rather than a misleading one.
        bool EnvironmentReady() const;

        // Skip reason codes for ShouldSkip / SoakMetrics::RecordEquipSkip.
        // Deliberately lowercase: the 'A'..'E' space belongs to attribution
        // case labels, and the two are recorded through different counters.
        //
        // The wheel-open and anti-spam skips went with the one selection path.
        // Huginn's own wheel picks DO reach here first: Wheeler equips before it
        // calls back, so the equip event arrives before WheelerClient marks it
        // (measured on LoreRim 2026-10-02: event at .096, callback at .102).
        // The pick is recorded as an outside selection, then relabelled as a
        // Wheeler pick -- or withdrawn, for a Remembrance swap-back -- when the
        // callback lands (SelectionTracker::Select / Withdraw). The player's own
        // wheel picks are outside selections, and a repeat event for one pick
        // merges into its pending selection.
        static constexpr char SKIP_NONE     = '\0';  // do not skip
        static constexpr char SKIP_NO_INPUT = 'n';    // a CONSUMABLE with no player input behind it (a script)
        static constexpr char SKIP_ENGINE   = 'e';    // a non-consumable with no input: the engine refilling
                                                      // the quiver, a bound weapon... NOT counted in skipped=
        static constexpr char SKIP_STALE    = 's';    // pipeline snapshot too old to attribute
        static constexpr char SKIP_DISABLED = 'x';    // learnFromExternalEquips off

        /// Which filter (if any) rejects this equip. SKIP_NONE = proceed to
        /// attribution. Returns the reason rather than a bool so the caller can
        /// record WHY nothing was attributed — see SoakMetrics::RecordEquipSkip.
        /// `via` receives how the player made it when there was player input.
        char ShouldSkip(RE::FormID formID, std::string& via) const;

        /// The A-E case label for this equip, from pipeline state; N for a
        /// spell learned since the pipeline last scored (0.23.45).
        std::string ComputeAttribution(RE::FormID formID) const;

        /// A spell the player learned this recently, or after the cached list
        /// was scored, is the N case rather than A: the pipeline has not had
        /// a run to score it (the magic menu pauses it). Not a miss.
        static constexpr std::chrono::seconds NEW_SPELL_WINDOW{ 120 };
    };

}  // namespace Huginn::Learning
