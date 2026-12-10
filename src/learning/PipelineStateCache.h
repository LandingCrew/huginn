#pragma once

#include "ScoredCandidate.h"
#include "core/FilterReason.h"
#include "core/DecisionLog.h"
#include "slot/SlotAssignment.h"
#include "slot/SlotClassifier.h"
#include <chrono>
#include <limits>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Huginn::Learning
{
    struct ShadowRun;   // learning/ChoiceShadow.h (R8.2)

    // =========================================================================
    // PIPELINE STATE CACHE
    // =========================================================================
    // Snapshots the most recent pipeline scoring results so that a player
    // selection can record what the pipeline "thought" at the moment of the
    // choice: external-equip attribution (the A-E case labels) and the
    // selection log v3 (SelectionLogV3), which records every eligible row.
    //
    // Updated by the update loop after each pipeline run (single writer).
    // Read when a selection is made (SelectionTracker::Select) and on
    // TESEquipEvent attribution -- rare readers.
    //
    // Holds one compact row per scored candidate (formID, slot class, rank and
    // score) rather than the ScoredCandidateList itself, which carries the
    // whole CandidateVariant and its strings.
    // =========================================================================

    class PipelineStateCache
    {
    public:
        static PipelineStateCache& GetSingleton()
        {
            static PipelineStateCache instance;
            return instance;
        }

        // How many leading rows of the ranked list get a reported rank (the
        // [Reach] attribution's near / far miss, the rank column of the v3
        // log). R8.4: a constant of its own, 10 -- what iTopNCandidates
        // (default and shipped value) gave it before -- so the legacy floors'
        // key no longer sets it.
        static constexpr size_t kReportedRankPrefix = 10;

        // Sentinel rank for candidates beyond the reported prefix (kReportedRankPrefix).
        // Until R7 their true rank was unknown (partial_sort left the tail
        // unordered); the list is fully sorted now, but attribution still
        // treats them as far-miss (B-low), never near-miss, as before. Consumers
        // compute overshoot = rank - displayedCount, which any real
        // displayedCount keeps far above FAR_MISS_SLOTS for this value.
        static constexpr size_t kUnrankedTail = std::numeric_limits<size_t>::max() / 2;

        /// One scored candidate as the pipeline saw it.
        struct ScoreRow
        {
            RE::FormID formID = 0;
            Candidate::SourceType sourceType{};
            Slot::SlotClassification slotClass = Slot::SlotClassification::Regular;  // SlotClassifier::Classify
            size_t rank = 0;            // kUnrankedTail past the sorted prefix
            double score = 0.0;         // R8.4: what it ranked on (SlotScore: mu)
            bool isWildcard = false;
            bool isRememberedOnly = false;
        };

        /// One filled slot on the current page.
        struct ShownSlot
        {
            size_t slotIndex = 0;
            RE::FormID formID = 0;
            std::string name;
            Slot::AssignmentType type = Slot::AssignmentType::Normal;  // Override / Wildcard / Remembered flags
            uint16_t uniqueID = 0;   // R4: the stack (weapons, armour), for the selection log v3
        };

        /// R4: one ELIGIBLE candidate of the run -- every item CandidateGenerator
        /// produced, whatever the old engine's floors said (R8.3: they drop
        /// nothing from the ranking). One row per item: a weapon stack is
        /// its own row (formID + uniqueID). Copied out of the run for the
        /// selection log v3 (learning/SelectionLogV3); nothing scores from it.
        struct EligibleRow
        {
            RE::FormID formID = 0;
            uint16_t uniqueID = 0;
            Candidate::SourceType sourceType{};
            int32_t count = 0;                  // inventory count (consumables, ammo, scrolls, torches), else 0
            float chargeFraction = 0.0f;        // weapons/staves: current / max enchantment charge
            bool enchanted = false;             // weapons/staves with an enchantment (charge applies)
            bool favorite = false;              // in the favourites menu (the v3 row's Favorite flag)
            std::shared_ptr<const Effect::CatalogEntry> instance;   // 0.24.64: ApparelCandidate::instance
            float wildcardPropensity = std::numeric_limits<float>::quiet_NaN();  // when it is a wildcard
            /// 0.23.56 (R8.2): the choice model (R8.3: the ranking's; mu from
            /// PipelineCoordinator::RankOnChoice, the page's part added by
            /// LogChoiceRows: the slot feature of the key it landed on): mu,
            /// its sd and the explanation (need, column; -1 learned, -2 none).
            /// No logit: kappa is the learner's, applied to a pick's choice set.
            float shadowMu = std::numeric_limits<float>::quiet_NaN();
            float shadowSd = std::numeric_limits<float>::quiet_NaN();
            int16_t exNeed = Core::DecisionLog::kExNone;
            int16_t exCol = -1;
        };

        /// R8.2: the choice model's tick of a run (its snapshot, v and W), so
        /// the selection log v3 scores the held rows the run never gathered
        /// with the same tick as the eligible ones (learning/ChoiceShadow.h).
        /// Null when the model did not rank the run. And the candidates the
        /// filters dropped (one row per item: form, unique ID, source,
        /// favourite), so a logged row the filters dropped carries the same
        /// Favorite flag an eligible one does (b's life reads it). (0.23.53 to
        /// 0.24.56 it also carried the old engine's view of the run.)
        struct TickRun
        {
            std::shared_ptr<const ShadowRun> shadow;
            std::vector<EligibleRow> dropped;
        };

        /// R4: the page as shown, without the scored list (cheap; the selection
        /// log v3 takes one per logged context).
        struct ShownPage
        {
            bool valid = false;
            size_t page = 0;
            size_t pageSlots = 0;
            float ageMs = 0.0f;
            uint64_t generation = 0;
            std::vector<ShownSlot> shown;
        };

        /// Everything the selection log needs, read under one lock so the scored
        /// list and the page come from the same pipeline run.
        struct Snapshot
        {
            bool valid = false;            // A pipeline run has been cached at all
            size_t page = 0;
            float ageMs = 0.0f;            // How old the run was when the snapshot was taken
            size_t sortedPrefix = 0;
            std::vector<ScoreRow> scores;  // Pipeline order; the first sortedPrefix are ranked
            std::vector<ShownSlot> shown;  // Current page, slot order

            [[nodiscard]] const ScoreRow* Find(RE::FormID formID) const
            {
                for (const auto& row : scores) {
                    if (row.formID == formID) return &row;
                }
                return nullptr;
            }
        };

        // Called from UpdateLoop after scoring + allocation.
        // sortedPrefix: number of leading entries in `scored` whose rank is
        // reported. Until R7 UtilityScorer sorted only the top N (partial_sort)
        // and the tail was in unspecified order; it sorts the whole list now,
        // but ranks beyond the prefix are still stored as kUnrankedTail, so
        // attribution classifies them as far-miss exactly as before.
        // R10: the list is in score order (no wildcard swap); a row is
        // isWildcard when the page shows its form as the wildcard (the first
        // row of the form, as the index keeps).
        // R4: `eligible` (moved in) and `pageSlots` are kept for the selection
        // log v3 only; attribution reads none of it.
        void Update(
            const Scoring::ScoredCandidateList& scored,
            const Slot::SlotAssignments& currentPageAssignments,
            size_t currentPage,
            size_t sortedPrefix,
            std::vector<EligibleRow> eligible = {},
            size_t pageSlots = 0,
            std::vector<Core::Filter::Dropped> filtered = {},
            TickRun tickRun = {})
        {
            std::unique_lock lock(m_mutex);

            m_timestamp.store(SteadyNow(), std::memory_order_release);
            m_scoredAt.store(SteadyNow(), std::memory_order_release);
            m_currentPage = currentPage;
            m_sortedPrefix = std::min(sortedPrefix, scored.size());
            m_valid = true;
            m_eligible = std::move(eligible);
            m_filtered = std::move(filtered);
            m_tickRun = std::move(tickRun);
            m_pageSlots = pageSlots;
            ++m_generation;

            RE::FormID wildForm = 0;
            for (const auto& a : currentPageAssignments) {
                if (a.IsWildcard() && !a.IsEmpty()) wildForm = a.formID;
            }

            m_scores.clear();
            m_scores.reserve(scored.size());
            m_index.clear();
            for (size_t i = 0; i < scored.size(); ++i) {
                const auto& sc = scored[i];
                const bool firstOfForm = !m_index.contains(sc.GetFormID());
                // FIRST row wins, as in Snapshot::Find. One FormID can have
                // several rows (the weapon registry keeps one per stack), and
                // the first is the best-ranked -- attribution and the selection
                // log must agree on which one they mean.
                m_index.try_emplace(sc.GetFormID(), m_scores.size());
                m_scores.push_back(ScoreRow{
                    .formID = sc.GetFormID(),
                    .sourceType = sc.GetSourceType(),
                    .slotClass = Slot::SlotClassifier::Classify(sc),
                    .rank = (i < sortedPrefix) ? i : kUnrankedTail,
                    .score = sc.SlotScore(),
                    .isWildcard = wildForm != 0 && sc.GetFormID() == wildForm && firstOfForm,
                    .isRememberedOnly = sc.isRememberedOnly,
                });
            }

            m_shown.clear();
            for (const auto& assignment : currentPageAssignments) {
                if (!assignment.IsEmpty() && assignment.formID != 0) {
                    m_shown.push_back(ShownSlot{ assignment.slotIndex, assignment.formID,
                        assignment.name, assignment.type, assignment.uniqueID });
                }
            }

            logger::trace("[PipelineStateCache] Updated: {} candidates, {} displayed, page {}",
                m_scores.size(), m_shown.size(), m_currentPage);
        }

        // Refresh the cache timestamp without changing data.
        // Called when the pipeline skips scoring (state unchanged) — the cached
        // candidates/assignments are still valid, just need a fresh timestamp
        // so IsStale() doesn't reject external equip events.
        // Lock-free: only touches an atomic counter, no mutex needed.
        void RefreshTimestamp()
        {
            m_timestamp.store(SteadyNow(), std::memory_order_release);
        }

        // Query for external equip attribution
        struct CandidateInfo
        {
            bool wasCandidate = false;
            size_t rank = 0;
            double score = 0.0;   // R8.4: SlotScore (was the old utility)
            bool wasDisplayed = false;
            size_t displayPage = 0;
        };

        [[nodiscard]] CandidateInfo GetCandidateInfo(RE::FormID formID) const
        {
            std::shared_lock lock(m_mutex);

            CandidateInfo info;

            if (auto it = m_index.find(formID); it != m_index.end()) {
                const auto& row = m_scores[it->second];
                info.wasCandidate = true;
                info.rank = row.rank;
                info.score = row.score;
            }

            for (const auto& s : m_shown) {
                if (s.formID == formID) {
                    info.wasDisplayed = true;
                    info.displayPage = m_currentPage;
                    break;
                }
            }

            return info;
        }

        /// Copy of the last run, for a selection to keep until it confirms.
        [[nodiscard]] Snapshot TakeSnapshot() const
        {
            Snapshot snap;
            snap.ageMs = AgeMs();

            std::shared_lock lock(m_mutex);
            snap.valid = m_valid;
            snap.page = m_currentPage;
            snap.sortedPrefix = m_sortedPrefix;
            snap.scores = m_scores;
            snap.shown = m_shown;
            return snap;
        }

        /// R4: the run counter (one per Update; 0 before the first).
        [[nodiscard]] uint64_t Generation() const
        {
            std::shared_lock lock(m_mutex);
            return m_generation;
        }

        /// R4: the eligible rows of the last run, if it is newer than
        /// `haveGeneration` (else nothing is copied and false is returned).
        /// 0.23.46: `filtered` (if given) gets the same run's dropped candidates.
        /// R8.2: `tickRun` (if given) the same run's TickRun.
        bool TakeEligibleIfNewer(uint64_t haveGeneration, std::vector<EligibleRow>& out, uint64_t& generation,
                                 std::vector<Core::Filter::Dropped>* filtered = nullptr,
                                 TickRun* tickRun = nullptr) const
        {
            std::shared_lock lock(m_mutex);
            if (m_generation == haveGeneration) return false;
            out = m_eligible;
            if (filtered) *filtered = m_filtered;
            if (tickRun) *tickRun = m_tickRun;
            generation = m_generation;
            return true;
        }

        /// 0.23.46: why the last run did not make this item a candidate, for
        /// the debug log's case-A lines: "unscored" when it was eligible but
        /// the scorer's floors left it out, the filter that dropped it, or
        /// "not-gathered" when no registry produced it at all.
        [[nodiscard]] std::string_view NotCandidateReason(RE::FormID formID) const
        {
            std::shared_lock lock(m_mutex);
            for (const auto& row : m_eligible) {
                if (row.formID == formID) return "unscored";
            }
            if (const auto reason = Core::Filter::Find(m_filtered, formID, 0)) {
                return Core::Filter::ReasonName(*reason);
            }
            return "not-gathered";
        }

        /// R4: the page as shown by the last run, and how old it is.
        [[nodiscard]] ShownPage TakeShown() const
        {
            ShownPage page;
            page.ageMs = AgeMs();
            std::shared_lock lock(m_mutex);
            page.valid = m_valid;
            page.page = m_currentPage;
            page.pageSlots = m_pageSlots;
            page.generation = m_generation;
            page.shown = m_shown;
            return page;
        }

        /// Was this item among the last run's eligible candidates -- generated
        /// and past CandidateFilters (owned or known, affordable under the
        /// uncastable-spell policy, not equipped, off cooldown)? The press
        /// grace asks before acting on an item the key showed a moment ago.
        /// uniqueID 0 matches any stack of the form, as SlotContent uses it.
        [[nodiscard]] bool IsEligible(RE::FormID formID, uint16_t uniqueID) const
        {
            if (formID == 0) return false;
            std::shared_lock lock(m_mutex);
            for (const auto& row : m_eligible) {
                if (row.formID == formID && (uniqueID == 0 || row.uniqueID == uniqueID)) {
                    return true;
                }
            }
            return false;
        }

        [[nodiscard]] size_t GetCandidateCount() const
        {
            std::shared_lock lock(m_mutex);
            return m_scores.size();
        }

        [[nodiscard]] size_t GetDisplayedCount() const
        {
            std::shared_lock lock(m_mutex);
            return m_shown.size();
        }

        [[nodiscard]] bool IsStale(float maxAgeMs = 500.0f) const
        {
            return AgeMs() > maxAgeMs;
        }

        /// When Update last stored a scored list (0.23.45). Unlike the stale
        /// check's timestamp, a skipped run (RefreshTimestamp) does not move
        /// it: a spell learned after it cannot be in the list.
        [[nodiscard]] std::chrono::steady_clock::time_point ScoredAt() const
        {
            return std::chrono::steady_clock::time_point(
                std::chrono::steady_clock::duration(m_scoredAt.load(std::memory_order_acquire)));
        }

    private:
        PipelineStateCache() = default;
        ~PipelineStateCache() = default;
        PipelineStateCache(const PipelineStateCache&) = delete;
        PipelineStateCache& operator=(const PipelineStateCache&) = delete;

        static int64_t SteadyNow()
        {
            return std::chrono::steady_clock::now().time_since_epoch().count();
        }

        [[nodiscard]] float AgeMs() const
        {
            auto cachedTicks = m_timestamp.load(std::memory_order_acquire);
            auto elapsed = std::chrono::steady_clock::duration(SteadyNow() - cachedTicks);
            return std::chrono::duration<float, std::milli>(elapsed).count();
        }

        mutable std::shared_mutex m_mutex;
        std::atomic<int64_t> m_timestamp{0};
        std::atomic<int64_t> m_scoredAt{0};   // ScoredAt; only Update moves it

        bool m_valid = false;
        size_t m_sortedPrefix = 0;
        std::vector<ScoreRow> m_scores;                     // Pipeline order
        std::unordered_map<RE::FormID, size_t> m_index;     // FormID -> m_scores index
        std::vector<ShownSlot> m_shown;                     // Current page, slot order
        size_t m_currentPage = 0;
        // R4 (selection log v3 only)
        std::vector<EligibleRow> m_eligible;
        std::vector<Core::Filter::Dropped> m_filtered;   // 0.23.46: the run's filter drops
        TickRun m_tickRun;                               // R8.2: the run's tick, for the held rows
        size_t m_pageSlots = 0;
        uint64_t m_generation = 0;
    };

}  // namespace Huginn::Learning
