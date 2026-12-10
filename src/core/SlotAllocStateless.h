#pragma once

// =============================================================================
// STATELESS PAGE (0.24.17) -- what the allocation builds from a ranking alone
// =============================================================================
// The live allocation (Core::SlotAlloc::Allocate, run by Slot::SlotAllocator)
// carries memory from run to run: the seating memory (the slot hold, home
// keys, seating), the Remembrance holds, the wildcard key's cached draw, and
// SlotLocker's locks after it. The combat upsert's challengers (0.24.29,
// core/CombatUpsert.h) are read off the page the run's ranking alone builds:
// the live allocation's own input with every piece of memory taken out
// (SlotAllocator's memoryless page):
//
//   kept      the layout (keys, classes, priorities, override filters), the
//             candidates (their classes, equipped flags, dedup keys, cap
//             classes), the active overrides, the [SlotLocker] settings the
//             allocation reads (class cap, fill job keys from Regular)
//   replaced  each candidate's score by `scores` (index-aligned with the live
//             input's candidates), and the candidates re-ordered by it the way
//             UtilityScorer::Rank orders the live list: RanksBefore on
//             (score, tie-break), exact ties in the live list's order
//   kept too  (0.24.61) the effect repeat discount's cluster order
//             (PageMemory::effectOrder), which the caller sets to the live
//             run's: so the memoryless page discounts the twins the live page
//             discounts, and an upsert does not ask for the twin the live page
//             keeps behind its leader (a second sword on a frozen key: gear
//             has no one-answer rule)
//   dropped   the seating memory (memoryAvailable false: no slot hold, home
//             keys or seating), the Remembrance holds, the wildcard (no pin,
//             no roll: the seat fills by rank like any key), the beliefs
//
// (0.24.17 to 0.24.56 it also built the pages of the old engine "A", mirrored
// in shadow beside the live engine; that shadow retired with the old engine.)
//
// Pure: standard library only (src/core/README.md). Reads nothing but its
// arguments and writes nothing but its result.
// =============================================================================

#include "core/SlotAllocCore.h"
#include "core/SlotScoreMath.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <span>
#include <vector>

namespace Huginn::Core::SlotAlloc
{
    /// In place, on the caller's own copy of an input: take the memory out
    /// (see the header) and rank the candidates on `scores` (indexed by the
    /// candidates' order at entry; a `scores` shorter than the candidates
    /// reads the unranked score past its end). The candidates are moved, not
    /// copied. `order` receives, for the candidate now at k, its index at
    /// entry.
    inline void MakeStateless(Input& in, std::span<const double> scores, std::vector<std::uint32_t>& order)
    {
        const std::size_t n = in.candidates.size();
        auto scoreOf = [&](std::size_t i) { return i < scores.size() ? scores[i] : kUnrankedScore; };
        order.resize(n);
        std::iota(order.begin(), order.end(), std::uint32_t{ 0 });
        std::stable_sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) {
            return RanksBefore(scoreOf(a), in.candidates[a].tieBreak, scoreOf(b), in.candidates[b].tieBreak);
        });
        std::vector<CandidateRec> ranked;
        ranked.reserve(n);
        for (const std::uint32_t i : order) {
            ranked.push_back(std::move(in.candidates[i]));
            ranked.back().score = scoreOf(i);
            ranked.back().beliefRow = kNone;
        }
        in.candidates = std::move(ranked);

        in.memoryAvailable = false;     // no seating memory: no slot hold, home keys or seating
        in.generationMatches = true;    // (read only with memory; true keeps clearedAllPages false)
        auto effectOrder = std::move(in.memory.effectOrder);
        in.memory = PageMemory{};
        in.memory.effectOrder = std::move(effectOrder);   // 0.24.61: kept (see the header)
        in.holds = {};                  // no Remembrance hold
        in.wildcard = Input::WildcardIn{};   // no pinned or rolled wildcard: the seat fills by rank
        // No beliefs: the hold that reads them needs the seating memory,
        // which this input does not have.
        in.beliefs = nullptr;
    }
}
