#pragma once

#include "ScorerConfig.h"
#include "context/VitalEnvelope.h"
#include "ScoredCandidate.h"
#include "WildcardManager.h"

#include <cstdint>
#include <limits>
#include <vector>

namespace Huginn::Scoring
{
    // =============================================================================
    // UTILITY SCORER -- the live scorer's duties
    // =============================================================================
    // Since the cutover (R8.3) nothing here ranks on utility, and since R8.4
    // nothing here computes it; 0.24.57 retired the old engine whose utility
    // it was. The name stays (a rename is not this change). What is left:
    //   - the rank sort (Rank, on SlotScore(): the choice score mu) and the
    //     wildcard manager (R10: the per-page cache and clocks; the
    //     allocation places and draws the wildcard on its key);
    //   - the magicka / stamina envelopes the needs read;
    //   - the [Recs] lines;
    //   - the [Scoring] config snapshot (ScorerSettings), of which the live
    //     pipeline reads only favoritesMode (the favorite_suppressed filter,
    //     the choice learner's battery).
    // =============================================================================

    class UtilityScorer
    {
    public:
        explicit UtilityScorer(const ScorerConfig& config = DefaultScorerConfig);
        ~UtilityScorer() = default;

        // R8.3: the whole list in rank order on SlotScore()'s score (stable;
        // R7 -- the slot fill reads past the top N). R10: nothing is swapped
        // into the ranking any more; the wildcard has a key of its own
        // (WildcardManager::Plan, then the allocation).
        void Rank(ScoredCandidateList& scored);

        // Configuration access
        [[nodiscard]] const ScorerConfig& GetConfig() const noexcept { return m_config; }
        void SetConfig(const ScorerConfig& config) { m_config = config; }

        // Component access (for advanced configuration)
        [[nodiscard]] WildcardManager& GetWildcardManager() noexcept { return m_wildcardMgr; }

        // @return true if a displayed exploration wildcard expired this tick
        //         (caller must force a pipeline run so the slot content swaps)
        [[nodiscard]] bool Update();

        // Reset state (e.g., on save load)
        void Reset();

        // R3, read-only: magicka / stamina as the envelopes hold them (what the
        // magicka_deficit / stamina_deficit needs read, needs.csv). No state
        // change; the envelopes tick
        // in Update as before.
        [[nodiscard]] float HeldMagicka(float raw) const noexcept { return m_magickaEnvelope.Value(raw); }
        [[nodiscard]] float HeldStamina(float raw) const noexcept { return m_staminaEnvelope.Value(raw); }

        // Recommendation logging (release-available; see DebugSettings::recLogVerbosity).
        // detail: unused since 0.24.57 (it appended the old engine's
        // inputs); kept so the periodic and the `hg recs` calls read alike.
        // force: bypass the membership-change dedup (on-demand `hg recs` dumps).
        // outsideU0 (R11): the run's outside option u0 (outcomes "three"),
        // printed in the header; NaN when the model has none.
        void LogTopCandidates(const ScoredCandidateList& ranked, size_t count = 5,
            bool detail = false, bool force = false,
            double outsideU0 = std::numeric_limits<double>::quiet_NaN()) const;

    private:
        ScorerConfig m_config;
        WildcardManager m_wildcardMgr;

        // The hold on magicka / stamina: the needs read it (HeldMagicka /
        // HeldStamina). Update thread, like the rest of scoring.
        Context::VitalEnvelope m_magickaEnvelope;
        Context::VitalEnvelope m_staminaEnvelope;
    };

}  // namespace Huginn::Scoring
