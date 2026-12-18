#pragma once

// =============================================================================
// CHOICE UPDATE (R8.2) -- the new learner's online update, pure
// =============================================================================
// One observed pick moves every weight its choice set informs (doc 9's P4, the
// diagonal Laplace step), in the order and form of tools/fit/fitlib.py's
// Model.info and its gradient:
//
//   P_i       = softmax over the choice set of logit_i = mu_i - kappa [off page]
//               (outcomes "picks": no outside option)
//   for each weight theta_kj (needs k with n_k != 0, recent rows with r_f != 0,
//   coefficient c = n_k or r_f; the strength block likewise; theta_covered with
//   c = 1 and x = covered):
//     E_j = sum_i P_i a_ij,  V_j = max(sum_i P_i a_ij^2 - E_j^2, 0)
//     precision_kj += c^2 V_j                 (sigma^2 = 1 / precision)
//     mu_kj        += sigma_kj^2 c (a_chosen,j - E_j)        step = variance
//   b (per item; export.item_precision's per-row form):
//     precision_b += sum_{rows of the item} P_i (1 - P_i)
//     mu_b        += sigma_b^2 sum_{rows of the item} (y_i - P_i)
// Every weight's step uses the same P (computed once, before any move), and
// the precision is raised before the step (the new variance sizes it).
//
// Owned rows (0.24.33, kOwnedColumns): a row is on the page only because one
// need let it through -- a heal for someone else (restore_health_other) while
// a teammate is hurt (ally_injured, which opens no_ally_aimed's pass) -- so
// what a pick says about it is about that need. Such a row's share of the
// gradient, s_i = min(n_owner, 1) of it (chosen: s a_chosen,j; the set:
// s P_i a_ij), moves the owner need's weights only; every other need's and
// recent row's weights step on the rest:
//     G_j      = a_chosen,j - E_j                     (the owner need)
//     G_j_rest = G_j - (s_ch a_chosen,j - sum_owned s_i P_i a_ij)   (the others)
// and the precision each rises by is the variance of what it steps on: the
// owner c^2 V_j, the others c^2 V_j_rest, V_j_rest the variance under P of
// a_ij (1 - s_i) (0.24.34, review of #258: with V_j for both, a column only
// owned rows carry, restore_health_other, gave the other needs no gradient
// but full precision every pick, freezing their weights at today's value
// with a confidence no evidence earned -- and the sd the hold reads with
// them). A row that also heals the player (restore_health beside
// restore_health_other: a self heal with an area) is not owned: it is on the
// page for the player's own wounds too (OwnedColumn::unless).
// Without it, a follower heal passed over in a fight sank across the
// ten-odd fight needs active at once (in_combat, enemy_casting,
// target_humanoid, a fire enemy, a Destruction loadout ... x
// restore_health_other: about 0 in the bootstrap, -0.1 to -0.17 after one
// evening, 2026-11-14), which together moved more than the one ally_injured
// weight: "not now" was learned as "never in a fight", -2 to -4 on Healing
// Aura on Target mid-fight. The strength block splits the same way; b and
// theta_covered are unchanged (b is per item: no need to blame).
// kappa and the feature weights do not move (format v1 gives them no
// precision).
//
// Weight bounds (core/WeightBounds.h, tools/fit/bounds.csv; [Learning]
// bWeightBounds): given a table, a pinned weight (lower == upper: the family
// columns fortify_skill / fortify_combat / fortify_vital, at 0, with the
// prior's variance from the load) is skipped like a scoped need's unread
// weight -- no step, no precision, not counted in weightsMoved, and GrowNeed
// leaves its variance -- and every other bounded weight (theta, strength)
// steps as above and then has its mean projected into its bounds (a buff
// weight never below 0). The variance step is kept
// (WeightBounds::Bound::Project says why). The recent_<family> rows are never
// bounded (2026-12-07): they step as without a table. Without a table (the
// switch off) the update is the code before the bounds, bit for bit.
//
// The choice set (ChoiceSet) is fitlib.build's, row for row: the context's
// rows then the decision's added rows; every row but the chosen one is
// skipped when its item was already taken from this context by an earlier
// pick (Plackett-Luce: co-picks are processed in order, each removing its
// item from the next pick's alternatives), when it is equipped, when it is
// neither shown, held nor eligible, or when its (form, uid) already entered.
// A row is off the page unless it was shown (or it is the chosen row of a key
// or wheel pick).
//
// The opportunity counter (OnsetCounter, GrowNeed): at a need's onset
// (rising to 0.5 with no episode open; an episode ends below 0.25, the
// episode tracker's hysteresis, core/NeedEpisodes.h) with an item on the page
// that answers it (its need term sum_j mu_kj a_j > 0), that need's theta
// variances grow by [Learning] fThetaProcessNoise. Counted per onset, not per
// second: a need that stays on adds nothing.
//
// The battery on b (BBelief): b keeps full strength for its useful life of
// play after the item's last pick (core/Battery.h, the old learner's curve),
// then fades back to its prior N(0, 0.25): the score reads
//   b_eff = r mu,   var_eff = r var + (1 - r) 0.25,   r = retention(play idle, n)
// A pick renews it from what is left (mu <- b_eff, var <- var_eff, n <- r n + 1,
// the clock restarts), as the old learner's pick does; an update that only
// passes an item over moves its stored mu and var but does not renew its life.
// That is an approximation for a faded passed-over item (r < 1): its P and
// gradient are computed from the read (b_eff, var_eff), but the precision and
// the step land on the stored belief, so the read moves by r var' grad instead
// of the exact var_eff' grad. It is conservative: with the stored var at most
// the prior's 0.25 (precision only grows from it), the read's step and its
// variance drop are never larger than the exact update on the read belief; a
// faded item under-learns from being passed over and never over-learns. At
// r = 1 (inside the useful life) it is exact. Renewing the clock instead would
// make a pass-over count as a use.
// A favourite in Boost mode lives fFavoriteLifeMult times longer (doc 9's open
// point: the lifetime route, no pseudo-picks).
//
// Pure: standard library only (src/core/README.md).
// =============================================================================

#include "core/Battery.h"
#include "core/ChoiceScore.h"
#include "core/DecisionLog.h"
#include "core/WeightBounds.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <set>
#include <span>
#include <utility>
#include <vector>

namespace Huginn::Core::Choice
{
    // -------------------------------------------------------------------------
    // The choice set (fitlib.build)
    // -------------------------------------------------------------------------
    [[nodiscard]] inline std::uint64_t StackKey(std::uint32_t form, std::uint16_t uid) noexcept
    {
        return (static_cast<std::uint64_t>(uid) << 32) | form;
    }

    struct SetEntry
    {
        std::size_t row = 0;     // index into the rows given (context rows, then added rows)
        bool chosen = false;
        bool offPage = false;
    };

    /// rows: the context's rows followed by the decision's added rows.
    /// taken: the stacks earlier picks of the same context already took.
    [[nodiscard]] inline std::vector<SetEntry> ChoiceSet(std::span<const DecisionLog::Row* const> rows,
                                                         std::size_t chosen, bool keyOrWheel,
                                                         const std::set<std::uint64_t>& taken)
    {
        namespace F = DecisionLog::Flag;
        std::vector<SetEntry> out;
        std::set<std::uint64_t> seen;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const DecisionLog::Row& r = *rows[i];
            const bool isCh = i == chosen;
            const std::uint64_t key = StackKey(r.form, r.uid);
            if (!isCh) {
                if (taken.contains(key)) continue;
                if (r.flags & F::Equipped) continue;
                if (!(r.flags & (F::Shown | F::Held | F::Eligible))) continue;
                if (seen.contains(key)) continue;
            }
            seen.insert(key);
            const bool onPage = (r.flags & F::Shown) || (isCh && keyOrWheel);
            out.push_back(SetEntry{ i, isCh, !onPage });
        }
        return out;
    }

    // -------------------------------------------------------------------------
    // The update
    // -------------------------------------------------------------------------
    struct Member
    {
        Attr attr;
        double covered = 0.0;
        std::uint32_t form = 0;
        bool offPage = false;
        Features feat{};
        double bMu = 0.0;     // b as the score reads it at the decision
        double bVar = 0.25;
    };

    /// One item's b move: precision += dPrec, then mu += var * grad.
    struct BMove
    {
        std::uint32_t form = 0;
        double dPrec = 0.0;
        double grad = 0.0;
    };

    struct UpdateResult
    {
        std::vector<double> P;          // per member, before the update
        double logpChosen = 0.0;
        std::size_t weightsMoved = 0;   // theta, strength, recent and covered weights touched
        std::vector<BMove> b;           // one per distinct item, in order of first appearance
    };

    /// The members' probabilities under the model as it stands.
    [[nodiscard]] inline std::vector<double> Probabilities(const Model& m, const Tick& t, std::span<const Member> set)
    {
        std::vector<double> z(set.size());
        double mx = -std::numeric_limits<double>::infinity();
        for (std::size_t i = 0; i < set.size(); ++i) {
            RowExtra x;
            x.covered = set[i].covered;
            x.bMu = set[i].bMu;
            x.bVar = set[i].bVar;
            x.feat = set[i].feat;
            x.offPage = set[i].offPage;
            z[i] = Score(m, t, set[i].attr, x, false).logit;
            mx = std::max(mx, z[i]);
        }
        if (m.three) mx = std::max(mx, t.u0);
        double sum = m.three ? std::exp(t.u0 - mx) : 0.0;
        for (double& v : z) {
            v = std::exp(v - mx);
            sum += v;
        }
        for (double& v : z) v /= sum;
        return z;
    }

    /// 0.24.33: a column whose rows one need lets onto the page (the header,
    /// "Owned rows"): a pick's evidence about such a row lands on that need's
    /// weights, not on every need active beside it.
    struct OwnedColumn
    {
        Effect::Col col;
        Needs::NeedId need;
        Effect::Col unless;   // 0.24.34: a row carrying this too is not owned (it is on the page for more)
    };
    inline constexpr std::array<OwnedColumn, 1> kOwnedColumns{ {
        { Effect::Col::restore_health_other, Needs::NeedId::ally_injured, Effect::Col::restore_health },
    } };
    // Update keeps one owner need per tick (the gradient split has one
    // "rest"); a second entry needs an owner per column there first.
    static_assert(kOwnedColumns.size() == 1, "ChoiceUpdate: one owned column until Update splits per column");
    // 0.24.69: a hand need's rows read the hand view (Update), never the owned split.
    static_assert(!NeedScope::Hand(static_cast<std::size_t>(kOwnedColumns[0].need)),
                  "ChoiceUpdate: an owner need cannot be a hand need");

    /// The owner need of a row under `t` and its share s (0: not owned): the
    /// first owned column the row carries whose need is active, when the row
    /// does not also carry that entry's `unless` column.
    struct Owner
    {
        std::int32_t need = -1;
        double share = 0.0;
    };
    [[nodiscard]] inline Owner OwnerOf(const Tick& t, const Attr& at) noexcept
    {
        for (const auto& oc : kOwnedColumns) {
            const auto j = static_cast<std::uint16_t>(oc.col);
            const auto u = static_cast<std::uint16_t>(oc.unless);
            const auto k = static_cast<std::size_t>(oc.need);
            if (k >= t.n.size() || !(t.n[k] > 0.0)) continue;
            bool has = false, also = false;
            for (const auto& [col, a] : at.a) {
                if (!(a > 0.0)) continue;
                if (col == j) has = true;
                if (col == u) also = true;
            }
            if (has && !also) return Owner{ static_cast<std::int32_t>(k), std::min(t.n[k], 1.0) };
        }
        return Owner{};
    }

    namespace Detail
    {
        inline void Step(Weight& w, double c, double V, double g) noexcept
        {
            const double prec = 1.0 / w.var + c * c * V;
            w.var = 1.0 / prec;
            w.mu += w.var * c * g;
        }

        /// The step, then the mean projected into its bounds (the variance as
        /// the step left it: WeightBounds::Bound::Project).
        inline void Step(Weight& w, double c, double V, double g, const WeightBounds::Bound& b) noexcept
        {
            Step(w, c, V, g);
            w.mu = b.Project(w.mu);
        }
    }

    /// bounds: the weight bounds to keep (core/WeightBounds.h), or none (the
    /// switch off: the update before the bounds, bit for bit).
    [[nodiscard]] inline UpdateResult Update(Model& m, const Tick& t, std::span<const Member> set, std::size_t chosen,
                                             const WeightBounds::Table* bounds = nullptr)
    {
        UpdateResult res;
        if (set.empty() || chosen >= set.size()) return res;
        res.P = Probabilities(m, t, set);
        res.logpChosen = std::log(std::max(res.P[chosen], 1e-300));

        // E_p a, E_p a^2 per column, both blocks; the owned rows' part
        // (0.24.33, the header) per column, for the one owner need a tick can
        // have per column (kOwnedColumns names one).
        // E2r / Es2r: E_p of the rest's square, (a (1 - s))^2, for V_rest.
        std::array<double, J> E{}, E2{}, Es{}, Es2{}, Eo{}, Eso{}, E2r{}, Es2r{};
        std::array<bool, J> touched{}, touchedS{};
        // 0.24.69, the hand view: what a hand need's row sees, a narcotic's
        // attributes as 0 (core/NeedScope.h Hand); read only when the set has
        // a narcotic (otherwise it is the rest's view, Vr / Gr, exactly).
        std::array<double, J> EH{}, E2H{}, EsH{}, Es2H{};
        std::array<bool, J> touchedH{}, touchedSH{};
        bool anyNarcotic = false;
        std::int32_t owner = -1;
        for (std::size_t i = 0; i < set.size(); ++i) {
            const double p = res.P[i];
            const Owner o = OwnerOf(t, set[i].attr);
            if (o.need >= 0) owner = o.need;
            const double keep = 1.0 - o.share;
            const bool narcotic = set[i].attr.narcotic;
            anyNarcotic = anyNarcotic || narcotic;
            for (const auto& [j, a] : set[i].attr.a) {
                E[j] += p * a;
                E2[j] += p * a * a;
                Eo[j] += o.share * p * a;
                E2r[j] += p * (keep * a) * (keep * a);
                touched[j] = true;
                if (!narcotic) {
                    EH[j] += p * keep * a;
                    E2H[j] += p * (keep * a) * (keep * a);
                    touchedH[j] = true;
                }
            }
            for (const auto& [j, s] : set[i].attr.s) {
                Es[j] += p * s;
                Es2[j] += p * s * s;
                Eso[j] += o.share * p * s;
                Es2r[j] += p * (keep * s) * (keep * s);
                touchedS[j] = true;
                if (!narcotic) {
                    EsH[j] += p * keep * s;
                    Es2H[j] += p * (keep * s) * (keep * s);
                    touchedSH[j] = true;
                }
            }
        }
        std::array<double, J> ach{}, sch{}, acho{}, scho{};
        const Owner oc = OwnerOf(t, set[chosen].attr);
        for (const auto& [j, a] : set[chosen].attr.a) {
            ach[j] = a;
            acho[j] = oc.share * a;
        }
        for (const auto& [j, s] : set[chosen].attr.s) {
            sch[j] = s;
            scho[j] = oc.share * s;
        }
        // The hand view's gradient and variance (0.24.69): the chosen row's
        // rest part, 0 when it is a narcotic, minus the set's expectation.
        std::array<double, J> VH{}, GH{}, VsH{}, GsH{};
        if (anyNarcotic) {
            const bool chosenN = set[chosen].attr.narcotic;
            const double keepC = 1.0 - oc.share;
            std::array<double, J> achH{}, schH{};
            if (!chosenN) {
                for (const auto& [j, a] : set[chosen].attr.a) achH[j] = keepC * a;
                for (const auto& [j, s] : set[chosen].attr.s) schH[j] = keepC * s;
            }
            for (std::size_t j = 0; j < J; ++j) {
                if (touchedH[j]) {
                    VH[j] = std::max(E2H[j] - EH[j] * EH[j], 0.0);
                    GH[j] = achH[j] - EH[j];
                }
                if (touchedSH[j]) {
                    VsH[j] = std::max(Es2H[j] - EsH[j] * EsH[j], 0.0);
                    GsH[j] = schH[j] - EsH[j];
                }
            }
        }
        std::vector<std::uint16_t> cols, colsS;
        std::array<double, J> V{}, G{}, Vr{}, Gr{}, Vs{}, Gs{}, Vsr{}, Gsr{};
        for (std::size_t j = 0; j < J; ++j) {
            if (touched[j]) {
                cols.push_back(static_cast<std::uint16_t>(j));
                V[j] = std::max(E2[j] - E[j] * E[j], 0.0);
                G[j] = ach[j] - E[j];
                // The owned rows' part taken out: the rest's gradient and its
                // variance (the header).
                const double Er = E[j] - Eo[j];
                Vr[j] = std::max(E2r[j] - Er * Er, 0.0);
                Gr[j] = G[j] - (acho[j] - Eo[j]);
            }
            if (touchedS[j]) {
                colsS.push_back(static_cast<std::uint16_t>(j));
                Vs[j] = std::max(Es2[j] - Es[j] * Es[j], 0.0);
                Gs[j] = sch[j] - Es[j];
                const double Esr = Es[j] - Eso[j];
                Vsr[j] = std::max(Es2r[j] - Esr * Esr, 0.0);
                Gsr[j] = Gs[j] - (scho[j] - Eso[j]);
            }
        }
        const bool st = m.HasStrength() && m.strength.size() == K * J;
        for (const std::uint16_t k : t.active) {
            const double c = t.n[k];
            const bool own = static_cast<std::int32_t>(k) == owner;
            // 0.24.69: a hand need's row learns from the set as it reads it, a
            // narcotic's attributes at 0; a column only narcotics carry is not
            // read by its row, so not moved.
            const bool handView = anyNarcotic && NeedScope::Hand(k);
            const auto& v = handView ? VH : (own ? V : Vr);
            const auto& g = handView ? GH : (own ? G : Gr);
            const auto& vs = handView ? VsH : (own ? Vs : Vsr);
            const auto& gs = handView ? GsH : (own ? Gs : Gsr);
            // 0.24.43: a scoped need learns only on its own effects
            // (core/NeedScope.h); the rest of its row is not read, so not moved.
            const bool scoped = NeedScope::Scoped(k);
            for (const std::uint16_t j : cols) {
                if (scoped && !NeedScope::Reaches(k, j)) continue;
                if (handView && !touchedH[j]) continue;
                if (bounds) {
                    // the weight bounds: a pinned weight is held, the rest projected
                    const WeightBounds::Bound b = bounds->Theta(k, j);
                    if (b.Fixed()) continue;
                    Detail::Step(m.Th(k, j), c, v[j], g[j], b);
                }
                else {
                    Detail::Step(m.Th(k, j), c, v[j], g[j]);
                }
                ++res.weightsMoved;
            }
            if (st) {
                for (const std::uint16_t j : colsS) {
                    if (scoped && !NeedScope::Reaches(k, j)) continue;
                    if (handView && !touchedSH[j]) continue;
                    auto& w = m.strength[static_cast<std::size_t>(k) * J + j];
                    if (bounds) {
                        const WeightBounds::Bound b = bounds->Theta(k, j);   // bounded as its presence column
                        if (b.Fixed()) continue;
                        Detail::Step(w, c, vs[j], gs[j], b);
                    }
                    else {
                        Detail::Step(w, c, vs[j], gs[j]);
                    }
                    ++res.weightsMoved;
                }
            }
        }
        for (std::size_t f = 0; f < m.recent.size() && f < t.r.size(); ++f) {
            const double c = t.r[f];
            if (c == 0.0) continue;
            auto& rr = m.recent[f];
            // the recent rows are never bounded (core/WeightBounds.h)
            for (const std::uint16_t j : cols) Detail::Step(rr.theta[j], c, Vr[j], Gr[j]);
            res.weightsMoved += cols.size();
            if (st && rr.strength.size() == J) {
                for (const std::uint16_t j : colsS) Detail::Step(rr.strength[j], c, Vsr[j], Gsr[j]);
                res.weightsMoved += colsS.size();
            }
        }
        // theta_covered: one weight, x = covered(i).
        {
            double Ec = 0.0, Ec2 = 0.0;
            bool any = false;
            for (std::size_t i = 0; i < set.size(); ++i) {
                const double c = set[i].covered;
                if (c == 0.0) continue;
                any = true;
                Ec += res.P[i] * c;
                Ec2 += res.P[i] * c * c;
            }
            if (any) {
                Detail::Step(m.covered, 1.0, std::max(Ec2 - Ec * Ec, 0.0), set[chosen].covered - Ec);
                ++res.weightsMoved;
            }
        }
        // b: per item, the per-row sums (export.item_precision; fitlib's bincount gradient).
        for (std::size_t i = 0; i < set.size(); ++i) {
            const std::uint32_t f = set[i].form;
            auto it = std::find_if(res.b.begin(), res.b.end(), [f](const BMove& b) { return b.form == f; });
            if (it == res.b.end()) {
                res.b.push_back(BMove{ f, 0.0, 0.0 });
                it = res.b.end() - 1;
            }
            const double p = res.P[i];
            it->dPrec += p * (1.0 - p);
            it->grad += (i == chosen ? 1.0 : 0.0) - p;
        }
        return res;
    }

    /// Apply one BMove to b's belief (mu, var).
    inline void ApplyB(double& mu, double& var, const BMove& mv) noexcept
    {
        const double prec = 1.0 / var + mv.dPrec;
        var = 1.0 / prec;
        mu += var * mv.grad;
    }

    // -------------------------------------------------------------------------
    // The battery on b
    // -------------------------------------------------------------------------
    inline constexpr double kPriorVarB = 0.25;   // sigma_b = 0.5 (fitlib.Model)

    struct BBelief
    {
        double mu = 0.0;
        double var = kPriorVarB;
        float n = 0.0f;            // the evidence (picks), as the old learner's trainCount
        double chosenAt = 0.0;     // play seconds at the last pick (at creation until one)
        bool favorite = false;     // last seen in the player's favourites
    };

    struct BRead
    {
        double mu = 0.0;
        double var = kPriorVarB;
        float retention = 1.0f;
    };

    [[nodiscard]] inline BRead ReadB(const BBelief& b, const Battery::MemoryLife& life, double now,
                                     double lifeMult = 1.0) noexcept
    {
        const float r = Battery::RetentionAt(life, now, b.chosenAt, b.n, lifeMult);
        const double rd = r;
        return BRead{ rd * b.mu, rd * b.var + (1.0 - rd) * kPriorVarB, r };
    }

    /// A pick of the item: its life restarts from the strength it has left.
    inline void RenewB(BBelief& b, const Battery::MemoryLife& life, double now, double lifeMult = 1.0) noexcept
    {
        const BRead e = ReadB(b, life, now, lifeMult);
        b.mu = e.mu;
        b.var = e.var;
        b.n = b.n * e.retention + 1.0f;
        b.chosenAt = now;
    }

    // -------------------------------------------------------------------------
    // The opportunity counter
    // -------------------------------------------------------------------------
    class OnsetCounter
    {
    public:
        static constexpr double kOnset = 0.5;    // core/NeedEpisodes.h EpisodeParams
        static constexpr double kExpiry = 0.25;

        /// The needs whose episode starts on this vector.
        [[nodiscard]] std::vector<std::uint16_t> Step(const std::array<double, K>& n)
        {
            std::vector<std::uint16_t> onsets;
            for (std::size_t k = 0; k < K; ++k) {
                if (!on_[k] && n[k] >= kOnset) {
                    on_[k] = true;
                    onsets.push_back(static_cast<std::uint16_t>(k));
                }
                else if (on_[k] && n[k] < kExpiry) {
                    on_[k] = false;
                }
            }
            return onsets;
        }
        void Reset() noexcept { on_.fill(false); }
        [[nodiscard]] bool On(std::size_t k) const noexcept { return k < K && on_[k]; }

    private:
        std::array<bool, K> on_{};
    };

    /// Does the item answer need k under the model as it stands (its need
    /// term sum_j mu_kj a_j, plus the strength block's, is above 0)?
    [[nodiscard]] inline bool Answers(const Model& m, std::size_t k, const Attr& at) noexcept
    {
        if (k >= K || m.theta.size() != K * J) return false;
        double s = 0.0;
        if (at.narcotic && NeedScope::Hand(k)) return false;   // 0.24.69: a hand need reaches no narcotic
        for (const auto& [j, a] : at.a) {
            if (NeedScope::Reaches(k, j)) s += m.Th(k, j).mu * a;
        }
        if (m.HasStrength() && m.strength.size() == K * J) {
            for (const auto& [j, x] : at.s) {
                if (NeedScope::Reaches(k, j)) s += m.strength[k * J + j].mu * x;
            }
        }
        return s > 0.0;
    }

    /// Process noise on need k's theta row (and its strength row): every
    /// variance grows by q. With weight bounds, a pinned weight's does not
    /// (it never learns, so there is nothing for the noise to keep open).
    inline void GrowNeed(Model& m, std::size_t k, double q, const WeightBounds::Table* bounds = nullptr) noexcept
    {
        if (!(q > 0.0) || k >= K || m.theta.size() != K * J) return;
        const bool st = m.HasStrength() && m.strength.size() == K * J;
        if (bounds) {
            for (std::size_t j = 0; j < J; ++j) {
                if (bounds->Theta(k, j).Fixed()) continue;
                m.Th(k, j).var += q;
                if (st) m.strength[k * J + j].var += q;
            }
            return;
        }
        for (std::size_t j = 0; j < J; ++j) m.Th(k, j).var += q;
        if (st) {
            for (std::size_t j = 0; j < J; ++j) m.strength[k * J + j].var += q;
        }
    }
}
