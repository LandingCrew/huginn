#pragma once

#include "candidate/CandidateTypes.h"
#include "core/CapFacets.h"
#include "core/DiscoveryBoost.h"
#include "core/SlotScoreMath.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <memory>
#include <vector>

namespace Huginn::Core::Choice
{
    class BeliefTable;   // core/ChoiceBeliefs.h (R9)
}

namespace Huginn::Scoring
{
    // =============================================================================
    // SCORED CANDIDATE - Wraps a candidate with its rank score (R8.3: mu)
    // =============================================================================
    struct ScoredCandidate
    {
        Candidate::CandidateVariant candidate;  // The actual candidate (spell/item/weapon/etc)
        // R8.3: what the slot code ranks on (SlotScore()): the choice score mu
        // (core/ChoiceScore.h, core/ChoiceLive.h), any sign. -inf until scored.
        Core::SlotScore score = Core::kUnrankedScore;

        // R8.3: the choice score's parts, for [Recs], `hg recs`, the
        // explanation label and the reason hold. Unset (need -1) on a row the
        // ranking did not make.
        struct ChoiceParts
        {
            double var = 0.0;          // sigma^2 under the diagonal approximation
            double needMu = 0.0;       // the need terms' part of mu
            double b = 0.0;            // b as read now (the battery applied)
            double bVar = 0.0;         // b's variance as read now (part of var)
            // 0.24.14: the discovery boost's multiplier on b's variance, for
            // the wildcard draw ONLY (core/DiscoveryBoost.h: a newly gained
            // item; 1 otherwise). var, the challenger rule and the log read
            // the unboosted posterior.
            double discovery = 1.0;
            double covered = 0.0;      // covered(i) after the upgrade gate
            struct Term { int16_t need = -1; int16_t col = -1; double value = 0.0; };
            std::array<Term, 3> top{};  // the three largest theta n a terms; top[0] is the explanation
            double explainedNeed = 0.0; // n_k of the explanation's need (the label's threshold)
            // R9: the ranking run's beliefs (one table per run, shared by
            // every row it ranked) and this row's index in it, for the slot
            // hold's challenger rule (sigma_Delta between two rows,
            // core/ChallengerRule.h) and the churn telemetry. Null on a row
            // the ranking did not make: the hold then uses the fixed margin.
            std::shared_ptr<const Core::Choice::BeliefTable> beliefs;
            uint32_t beliefRow = UINT32_MAX;

            /// The wildcard draw's variance: var with b's part x discovery.
            [[nodiscard]] double WildcardVar() const noexcept
            {
                return Core::Discovery::ExploreVar(var, bVar, discovery);
            }
        };
        ChoiceParts choice;
        // The explanation's need as a context reason (display/NeedReason.h),
        // None when it maps to none, its need is below the label threshold,
        // or the row is "learned". Feeds the reason hold and the label.
        Context::ContextReason explainedReason = Context::ContextReason::None;
        // Not ranked: added to the list only so a Remembrance hold can show it
        // (PipelineCoordinator::ScoreCandidates). Nothing but that hold may
        // place it -- the fill and the slot hold skip it.
        bool isRememberedOnly = false;
        // 0.24.17: the row's index in the run's candidate list (the ranking
        // pass's, PipelineCoordinator::RankOnChoice), which the eligible rows
        // and the run's per-candidate vectors are aligned with; UINT32_MAX for
        // a row the ranking did not make (remembered-only).
        uint32_t runRow = UINT32_MAX;
        // R11: what the effect catalog says of the candidate (core/CapFacets.h),
        // for the slot classes, the label and the display: filled once per
        // pipeline run (PipelineCoordinator::ScoreCandidates). A row built
        // elsewhere leaves hasSubject false and is looked up on demand
        // (Slot::SlotClassifier::SubjectOf).
        Core::Facets::Subject subject;
        bool hasSubject = false;

        // ---------------------------------------------------------------------
        // Accessors for common candidate properties
        // ---------------------------------------------------------------------

        [[nodiscard]] RE::FormID GetFormID() const noexcept {
            return Candidate::GetFormID(candidate);
        }

        [[nodiscard]] uint16_t GetUniqueID() const noexcept {
            return Candidate::GetUniqueID(candidate);
        }

        [[nodiscard]] Candidate::SourceType GetSourceType() const noexcept {
            return Candidate::GetSourceType(candidate);
        }

        [[nodiscard]] std::string_view GetName() const noexcept {
            return Candidate::GetName(candidate);
        }

        /// What the slot code ranks on (src/core/SlotScoreMath.h): a score of
        /// any sign. R8.3: the choice score mu (`score`). A row that was never
        /// ranked (isRememberedOnly) is -inf, below every real score.
        [[nodiscard]] Core::SlotScore SlotScore() const noexcept {
            return isRememberedOnly ? Core::kUnrankedScore : score;
        }

        /// Rank on a utility through the R7 bridge, ln(u): for the slot
        /// harness and tests only (SlotCapture's mutations, the Debug
        /// suites), which state slot scores as utilities. 0.24.57: nothing
        /// live ranks on a utility since the old engine retired;
        /// tools/prune/r8_check.py keeps it out of every other file.
        void RankOnUtility(float u) noexcept {
            score = Core::BridgeScore(u);
        }

        // Check if this is a specific candidate type
        template<typename T>
        [[nodiscard]] bool Is() const noexcept {
            return Candidate::IsType<T>(candidate);
        }

        // Get as specific type (throws if wrong type)
        template<typename T>
        [[nodiscard]] const T& As() const {
            return Candidate::GetAs<T>(candidate);
        }

        // Try to get as specific type (returns nullptr if wrong type)
        template<typename T>
        [[nodiscard]] const T* TryAs() const noexcept {
            return Candidate::TryGetAs<T>(candidate);
        }

        // Check if candidate is favorited (where applicable)
        [[nodiscard]] bool IsFavorited() const noexcept {
            return Candidate::IsFavorited(candidate);
        }

        // ---------------------------------------------------------------------
        // Comparison operators (for sorting)
        // ---------------------------------------------------------------------

        // DPS for the tie-break below: damage x attack speed, and 0 for
        // anything that is not a weapon.
        //
        // Zero rather than "skip the comparison for non-weapons", which would
        // break strict weak ordering: two tied weapons would order against each
        // other while each compared equal to a tied spell, and std::sort on an
        // intransitive comparator is undefined. Ordering on the pair
        // (score, dps) with dps 0 off-weapon is a proper lexicographic
        // ordering. The cost is that a spell tying a weapon exactly loses the
        // tie -- arbitrary, but it was arbitrary before too.
        [[nodiscard]] float TieBreakDps() const noexcept {
            const auto* weapon = TryAs<Candidate::WeaponCandidate>();
            return weapon ? weapon->damage * weapon->speed : 0.0f;
        }

        // Sort by the score descending (R8.3: mu; higher = better), then by
        // DPS (core/SlotScoreMath.h RanksBefore), and on a tie of both the
        // caller's std::stable_sort keeps the generation order.
        //
        // The DPS tie-break exists because two instances of ONE base form score
        // IDENTICALLY: b and cap(i) are properties of the
        // form, so a tempered Iron Dagger and a plain one come out equal to
        // the last bit and the sort order alone decided which one the player
        // was offered (observed under the old scorer 2026-09-19: u=0.768 for
        // both, the plain one shown at 19:56 and the tempered one at 20:13).
        //
        // Exact equality, deliberately, not an epsilon: an epsilon comparison
        // is not transitive (a~b, b~c, a<c), which is undefined behaviour in
        // std::sort. No durability in this game, so the better copy of a
        // weapon is always the one to want.
        bool operator<(const ScoredCandidate& other) const noexcept {
            return Core::RanksBefore(score, TieBreakDps(), other.score, other.TieBreakDps());
        }

        bool operator==(const ScoredCandidate& other) const noexcept {
            return GetFormID() == other.GetFormID() &&
                   GetSourceType() == other.GetSourceType();
        }
    };

    // =============================================================================
    // SCORED CANDIDATE LIST - Type alias for convenience
    // =============================================================================
    using ScoredCandidateList = std::vector<ScoredCandidate>;

}  // namespace Huginn::Scoring
