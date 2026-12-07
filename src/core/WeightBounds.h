#pragma once

// =============================================================================
// WEIGHT BOUNDS -- the fit's bounds.csv, held by the online learner too
// =============================================================================
// The buff-pairs design (2026-12-06): the family columns fortify_skill,
// fortify_combat and fortify_vital are held at 0 under every need (their lift
// moved to the specific columns and to skill_matches_hand), and a buff weight
// (every fortify_*_* and regen_* column, the regen family, skill_matches_hand)
// is never below 0: "a buff is worth something or nothing, never minus".
// tools/fit/bounds.csv is the one table; the offline fit reads it
// (fitlib.read_bounds, theta_bounds) and so does the game, through the rules
// tools/fit/make_weight_bounds.py generates into core/WeightBoundRules.h.
// Without this, play would move the held weights off 0 and push buff weights
// below it, and the next refit's bootstrap would disagree with the live model.
//
// Matching, as fitlib.theta_bounds: a rule's need glob against the row's name,
// its column glob against the column id (fnmatchcase, * and ? only: the
// generator refuses [ ]). Row names: a need's id (theta and the strength
// block, which is bounded as its presence column), "(bias)" for theta_bias. A
// weight several rules match takes their intersection; lower == upper pins it.
// The recent_<family> rows are never bounded, whatever a glob would match
// (2026-12-07, bounds.csv's first row): their weights say what another use of
// a family just used is worth, and "just drank one, a second is worth less"
// is a negative weight on a buff column too. Until then `*` matched them.
//
// What the learner does with them (core/ChoiceUpdate.h, ChoiceLearner):
//   - a pinned weight is never stepped and never grows (GrowNeed): its mean
//     and variance stay as the load left them, like a scoped need's unread
//     weights (core/NeedScope.h), except that a pinned weight is still read
//     by the score (at its bound, 0: no term; its variance enters sd: the
//     challenger hold, the wildcard draw);
//   - a bounded weight steps as before, then its mean is projected into
//     [lower, upper]; the variance update is kept as is (see Project);
//   - on load (the bootstrap, a cosave's THTA, the switch turned on) every
//     mean outside its bounds is clamped once (Clamp), and every pinned
//     weight's variance is set to the prior's, kPinnedVar (2026-12-07: what
//     the fit gives a pinned weight, export.py writing 1 / sig_dense^2; the
//     shipped bootstrap's pinned family weights carried 0.83 - 0.98 from the
//     fit that lifted them, which widened every fortify potion's sd in a
//     fight); counted for the log.
// [Learning] bWeightBounds = false turns all of it off: Update and GrowNeed
// given no table are the code before the bounds, bit for bit.
//
// Pure: standard library only (src/core/README.md).
// =============================================================================

#include "core/ChoiceScore.h"
#include "core/EffectColumns.h"
#include "core/NeedIds.h"
#include "core/WeightBoundRules.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Huginn::Core::WeightBounds
{
    inline constexpr std::string_view kBiasRow = "(bias)";

    /// The variance a pinned weight carries: the fit's dense prior
    /// (fitlib.Model sig_dense, generated into core/WeightBoundRules.h; the
    /// precision export.py writes for a pinned weight, and the variance
    /// core/Bootstrap.h gives a dense weight the file lacks).
    inline constexpr double kPinnedVar = 1.0 / FitPrior::kPrecisionDense;

    /// One weight's bounds; both infinite: free.
    struct Bound
    {
        double lo = -kNoBound;
        double hi = kNoBound;

        [[nodiscard]] constexpr bool Free() const noexcept { return lo == -kNoBound && hi == kNoBound; }
        /// lower == upper: held there.
        [[nodiscard]] constexpr bool Fixed() const noexcept { return lo == hi; }
        [[nodiscard]] constexpr bool Within(double mu) const noexcept { return mu >= lo && mu <= hi; }
        /// The mean projected into the bounds. Only the mean: the posterior
        /// truncated at the bound would also narrow, but a weight held at 0
        /// by repeated evidence for "minus" would then grow ever more certain
        /// of 0 and slow to rise when the evidence turns; the step's own
        /// variance update is kept, so the sd says what the data said.
        [[nodiscard]] constexpr double Project(double mu) const noexcept { return std::min(std::max(mu, lo), hi); }
    };

    /// fnmatch.fnmatchcase with * (any run, empty included) and ? (one byte).
    [[nodiscard]] constexpr bool GlobMatch(std::string_view pat, std::string_view s) noexcept
    {
        std::size_t p = 0, i = 0, star = std::string_view::npos, mark = 0;
        while (i < s.size()) {
            if (p < pat.size() && (pat[p] == '?' || (pat[p] != '*' && pat[p] == s[i]))) {
                ++p;
                ++i;
            }
            else if (p < pat.size() && pat[p] == '*') {
                star = p++;
                mark = i;
            }
            else if (star != std::string_view::npos) {
                p = star + 1;
                i = ++mark;
            }
            else {
                return false;
            }
        }
        while (p < pat.size() && pat[p] == '*') ++p;
        return p == pat.size();
    }

    /// The rules matched against the build's theta rows (and the bias row) and
    /// columns once: a bit per rule for each row and each column; a weight's
    /// rules are the bits both carry. No recent_<family> row is matched.
    class Table
    {
    public:
        using Mask = std::uint64_t;
        static constexpr std::size_t kMaxRules = 64;

        explicit Table(std::span<const Rule> rules)
        {
            const std::size_t n = std::min(rules.size(), kMaxRules);
            rules_.assign(rules.begin(), rules.begin() + static_cast<std::ptrdiff_t>(n));
            auto rowMask = [&](std::string_view row) {
                Mask m = 0;
                for (std::size_t r = 0; r < rules_.size(); ++r) {
                    if (GlobMatch(rules_[r].need, row)) m |= Mask{ 1 } << r;
                }
                return m;
            };
            for (std::size_t k = 0; k < Choice::K; ++k) need_[k] = rowMask(Needs::kNeeds[k].id);
            for (std::size_t j = 0; j < Choice::J; ++j) {
                Mask c = 0;
                for (std::size_t r = 0; r < rules_.size(); ++r) {
                    if (GlobMatch(rules_[r].column, Effect::kColumns[j].id)) c |= Mask{ 1 } << r;
                }
                col_[j] = c;
            }
            bias_ = rowMask(kBiasRow);
        }

        /// theta[k][j], and strength[k][j] (bounded as its presence column).
        [[nodiscard]] Bound Theta(std::size_t k, std::size_t j) const noexcept
        {
            return k < Choice::K && j < Choice::J ? Of(need_[k], j) : Bound{};
        }
        /// theta_bias[j].
        [[nodiscard]] Bound Bias(std::size_t j) const noexcept { return j < Choice::J ? Of(bias_, j) : Bound{}; }
        /// Does column j carry any rule (a quick skip for the rest)?
        [[nodiscard]] bool Column(std::size_t j) const noexcept { return j < Choice::J && col_[j] != 0; }
        [[nodiscard]] std::size_t RuleCount() const noexcept { return rules_.size(); }

    private:
        [[nodiscard]] Bound Of(Mask row, std::size_t j) const noexcept
        {
            Mask m = row & col_[j];
            Bound b;
            while (m) {
                const auto r = static_cast<std::size_t>(std::countr_zero(m));
                m &= m - 1;
                b.lo = std::max(b.lo, rules_[r].lower);
                b.hi = std::min(b.hi, rules_[r].upper);
            }
            return b;
        }

        std::vector<Rule> rules_;
        std::array<Mask, Choice::K> need_{};
        std::array<Mask, Choice::J> col_{};
        Mask bias_ = 0;
    };

    static_assert(kRules.size() <= Table::kMaxRules, "WeightBounds: a rule mask holds 64 rules");

    /// The table of tools/fit/bounds.csv (core/WeightBoundRules.h), built once.
    [[nodiscard]] inline const Table& Shipped()
    {
        static const Table t{ std::span<const Rule>(kRules) };
        return t;
    }

    // -------------------------------------------------------------------------
    // Visiting every bounded weight of a model
    // -------------------------------------------------------------------------
    enum class Block : std::uint8_t { Theta, Strength, Bias };

    /// f(block, bound, weight) for every bounded weight with a belief
    /// (theta, strength; a Weight&, const for a const model); g(bound, value)
    /// for theta_bias. The recent rows are never bounded.
    template <class M, class F, class G>
    void ForEachBounded(M& m, const Table& t, F&& f, G&& g)
    {
        using Choice::J;
        using Choice::K;
        const bool th = m.theta.size() == K * J;
        const bool st = m.HasStrength() && m.strength.size() == K * J;
        for (std::size_t k = 0; k < K; ++k) {
            for (std::size_t j = 0; j < J; ++j) {
                if (!t.Column(j)) continue;
                const Bound b = t.Theta(k, j);
                if (b.Free()) continue;
                if (th) f(Block::Theta, b, m.theta[k * J + j]);
                if (st) f(Block::Strength, b, m.strength[k * J + j]);
            }
        }
        if (m.bias.size() == J) {
            for (std::size_t j = 0; j < J; ++j) {
                if (!t.Column(j)) continue;
                const Bound b = t.Bias(j);
                if (!b.Free()) g(b, m.bias[j]);
            }
        }
    }

    /// What a load's clamp moved: means outside their bounds, by block; and
    /// the pinned weights whose variance was not the prior's.
    struct ClampReport
    {
        std::size_t pinned = 0;     // a pinned weight's mean set to its bound
        std::size_t lower = 0;      // a mean below its lower bound raised to it
        std::size_t upper = 0;      // a mean above its upper bound lowered to it
        std::size_t theta = 0, strength = 0, bias = 0;   // the same, by block
        double largest = 0.0;       // the largest |move|
        std::size_t pinnedVar = 0;  // a pinned weight's variance set to kPinnedVar
        double pinnedVarMax = 0.0;  // the largest variance so replaced
        /// Means moved (the variance resets are counted apart).
        [[nodiscard]] std::size_t Total() const noexcept { return pinned + lower + upper; }
        /// Anything changed, a mean or a pinned weight's variance.
        [[nodiscard]] bool Changed() const noexcept { return Total() + pinnedVar > 0; }
    };

    /// Every mean into its bounds, and every pinned weight's variance to the
    /// prior's (kPinnedVar; the other variances are left as they are);
    /// returns what changed.
    inline ClampReport Clamp(Choice::Model& m, const Table& t)
    {
        ClampReport rep;
        auto one = [&](Block blk, const Bound& b, double& mu) {
            // A NaN mean is left alone (Within is false, but there is nothing
            // to project): the cosave's reader drops non-finite entries.
            if (b.Within(mu) || std::isnan(mu)) return;
            const double to = b.Project(mu);
            rep.largest = std::max(rep.largest, std::abs(to - mu));
            if (b.Fixed()) ++rep.pinned;
            else if (mu < b.lo) ++rep.lower;
            else ++rep.upper;
            switch (blk) {
            case Block::Theta: ++rep.theta; break;
            case Block::Strength: ++rep.strength; break;
            case Block::Bias: ++rep.bias; break;
            }
            mu = to;
        };
        ForEachBounded(m, t,
                       [&](Block blk, const Bound& b, Choice::Weight& w) {
                           one(blk, b, w.mu);
                           // a pinned weight never learns: it carries the prior's
                           // variance, as the fit gives it (a NaN is reset too)
                           if (b.Fixed() && !(w.var == kPinnedVar)) {
                               if (std::isfinite(w.var)) rep.pinnedVarMax = std::max(rep.pinnedVarMax, w.var);
                               ++rep.pinnedVar;
                               w.var = kPinnedVar;
                           }
                       },
                       [&](const Bound& b, double& v) { one(Block::Bias, b, v); });
        return rep;
    }

    /// `hg theta`: the bounded weights and where they sit.
    struct Census
    {
        std::size_t pinned = 0;        // held at their bound
        std::size_t bounded = 0;       // lower- or upper-bounded, free inside
        std::size_t atBound = 0;       // ... whose mean sits on a bound now
        std::size_t outside = 0;       // means outside their bounds (0 while the bounds are on)
    };

    [[nodiscard]] inline Census Count(const Choice::Model& m, const Table& t)
    {
        Census c;
        auto one = [&](const Bound& b, double mu) {
            if (!b.Within(mu)) ++c.outside;
            if (b.Fixed()) {
                ++c.pinned;
                return;
            }
            ++c.bounded;
            if (mu == b.lo || mu == b.hi) ++c.atBound;
        };
        ForEachBounded(m, t, [&](Block, const Bound& b, const Choice::Weight& w) { one(b, w.mu); },
                       [&](const Bound& b, double v) { one(b, v); });
        return c;
    }
}
