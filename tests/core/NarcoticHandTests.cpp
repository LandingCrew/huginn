// The hand needs reach no narcotic (0.24.69, core/NeedScope.h Hand).
//
// 2026-12-18 09:54:48: a battleaxe drawn, out of a fight, and Skooma ranked
// first (mu +5.05) on loadout_two_handed x fortify_skill_two_handed +3.32 and
// x fortify_vital_stamina +2.72, above every carry-weight potion; its 30
// minutes of -100 maximum magicka and stamina had no weight against it.
// 0.24.66 had taken the narcotic out of skill_matches_hand only. Here: the
// rule (needs.csv scope "hand"), a(i)'s flag, the score's narcotic view, the
// gap's variance, the explanations, the update (a finite-difference check of
// its gradient), and every row that is not a narcotic left exactly as it was.

#include "core/ChoiceBeliefs.h"
#include "core/ChoiceLive.h"
#include "core/ChoiceScore.h"
#include "core/ChoiceUpdate.h"
#include "core/NeedScope.h"

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <ostream>
#include <random>
#include <vector>

using namespace Huginn::Core;
namespace C = Huginn::Core::Choice;
using Effect::Col;
using Needs::NeedId;

namespace
{
    constexpr std::size_t Ix(NeedId k) { return static_cast<std::size_t>(k); }
    constexpr std::uint16_t Jx(Col j) { return static_cast<std::uint16_t>(j); }

    constexpr std::size_t kTwoH = Ix(NeedId::loadout_two_handed);
    constexpr std::size_t kStam = Ix(NeedId::stamina_deficit);
    constexpr std::size_t kCombat = Ix(NeedId::in_combat);
    constexpr std::uint16_t kF2H = Jx(Col::fortify_skill_two_handed);
    constexpr std::uint16_t kFStam = Jx(Col::fortify_vital_stamina);
    constexpr std::uint16_t kRH = Jx(Col::restore_health);

    // LoreRim's Skooma as the catalog reads it (the columns the score saw at
    // 09:54:48, and narcotic); a Fortify Two-Handed potion with the same two.
    const std::vector<C::SparseCol> kSkooma{ { kF2H, 1.0 }, { kFStam, 1.0 }, { C::kNarcoticCol, 1.0 } };
    const std::vector<C::SparseCol> kPotion{ { kF2H, 1.0 }, { kFStam, 1.0 } };

    C::Model Flat(C::Grading g = C::Grading::Graded)
    {
        C::Model m;
        m.grading = g;
        m.theta.assign(C::K * C::J, C::Weight{ 0.0, 0.09 });
        if (g == C::Grading::PresenceStrength) m.strength.assign(C::K * C::J, C::Weight{ 0.0, 0.04 });
        return m;
    }

    // A model with random weights on a handful of columns, every need.
    C::Model Random(std::mt19937& rng, const std::vector<std::uint16_t>& cols, C::Grading g)
    {
        std::uniform_real_distribution<double> mu(-2.0, 2.0), var(0.01, 0.5);
        C::Model m = Flat(g);
        for (std::size_t k = 0; k < C::K; ++k) {
            for (const auto j : cols) {
                m.Th(k, j) = C::Weight{ mu(rng), var(rng) };
                if (m.HasStrength()) m.strength[k * C::J + j] = C::Weight{ mu(rng), var(rng) };
            }
        }
        m.bias.assign(C::J, 0.0);
        for (const auto j : cols) m.bias[j] = mu(rng) * 0.1;
        return m;
    }

    std::array<double, C::K> NeedsOn(std::initializer_list<std::pair<std::size_t, double>> on)
    {
        std::array<double, C::K> n{};
        for (const auto& [k, v] : on) n[k] = v;
        return n;
    }
}

TEST_CASE("narcotic: the hand needs are needs.csv's scope \"hand\" -- hands_empty and the eleven loadouts")
{
    std::size_t hands = 0;
    for (std::size_t k = 0; k < Needs::kNeedCount; ++k) {
        if (!NeedScope::Hand(k)) continue;
        ++hands;
        const auto id = Needs::kNeeds[k].id;
        INFO(id);
        CHECK((id == "hands_empty" || id.starts_with("loadout_")));
        CHECK_FALSE(NeedScope::Scoped(k));   // a hand need is not also scoped
    }
    CHECK(hands == 12);
    CHECK_FALSE(NeedScope::Hand(kStam));
    CHECK_FALSE(NeedScope::Hand(kCombat));
    CHECK_FALSE(NeedScope::Hand(Needs::kNeedCount));   // out of range

    CHECK(NeedScope::ReachesItem(kTwoH, kF2H, false));
    CHECK_FALSE(NeedScope::ReachesItem(kTwoH, kF2H, true));
    CHECK(NeedScope::ReachesItem(kStam, kFStam, true));
    // a scoped need stays scoped, narcotic or not
    constexpr std::size_t kLock = Ix(NeedId::lock_in_crosshair);
    CHECK_FALSE(NeedScope::ReachesItem(kLock, Jx(Col::timing_instant), false));
    CHECK(NeedScope::ReachesItem(kLock, Jx(Col::utility_unlock), true));
}

TEST_CASE("narcotic: a(i) carries the flag from the cap's narcotic column, in every grading")
{
    for (const auto g : { C::Grading::Graded, C::Grading::Presence, C::Grading::PresenceStrength }) {
        CHECK(C::MakeAttr(g, kSkooma, {}).narcotic);
        CHECK_FALSE(C::MakeAttr(g, kPotion, {}).narcotic);
        // a narcotic column at 0 is no narcotic
        CHECK_FALSE(C::MakeAttr(g, std::vector<C::SparseCol>{ { kF2H, 1.0 }, { C::kNarcoticCol, 0.0 } }, {}).narcotic);
        // a cross-feature on the column is not the cap's
        CHECK_FALSE(C::MakeAttr(g, kPotion, std::vector<C::SparseCol>{ { C::kNarcoticCol, 1.0 } }).narcotic);
    }
    // from the catalog's cap
    Effect::Cap cap{ Effect::Value{ Col::fortify_skill_two_handed, 0.5f }, Effect::Value{ Col::narcotic, 1.0f } };
    CHECK(C::MakeAttr(C::Grading::Graded, &cap, std::array<float, DecisionLog::kCrossCount>{}).narcotic);
}

TEST_CASE("narcotic: 2026-12-18 09:54:48 -- a battleaxe in hand lifts the potion, not Skooma")
{
    C::Model m = Flat();
    m.Th(kTwoH, kF2H).mu = 3.32;
    m.Th(kTwoH, kFStam).mu = 2.72;
    m.Th(kStam, kFStam).mu = 1.0;
    const auto t = C::MakeTick(m, NeedsOn({ { kTwoH, 1.0 }, { kStam, 0.5 } }), {});
    CHECK(t.hand);
    const auto skooma = C::MakeAttr(m.grading, kSkooma, {});
    const auto potion = C::MakeAttr(m.grading, kPotion, {});
    const C::RowScore s = C::Score(m, t, skooma, {});
    const C::RowScore p = C::Score(m, t, potion, {});
    CHECK(p.mu == doctest::Approx(3.32 + 2.72 + 0.5));
    CHECK(s.mu == doctest::Approx(0.5));   // stamina_deficit x fortify_vital_stamina only
    // its variance has no hand need's part either
    // every column's W is 1^2 * 0.09 (loadout_two_handed) + 0.5^2 * 0.09
    // (stamina_deficit); Skooma's three columns (narcotic is one) read only
    // the second
    CHECK(s.var == doctest::Approx(3 * 0.25 * 0.09));
    CHECK(p.var == doctest::Approx(2 * (0.09 + 0.25 * 0.09)));
    // the explanation names the need that reads it
    CHECK(s.exNeed == static_cast<std::int16_t>(kStam));
    CHECK(s.exCol == static_cast<std::int16_t>(kFStam));
    CHECK(p.exNeed == static_cast<std::int16_t>(kTwoH));
    const auto top = C::Top3(m, t, skooma);
    REQUIRE(top[0].Valid());
    CHECK(top[0].need == static_cast<std::int16_t>(kStam));
    CHECK_FALSE(top[1].Valid());
    // a hand need never says a narcotic answers it; a need that reads it can
    CHECK_FALSE(C::Answers(m, kTwoH, skooma));
    CHECK(C::Answers(m, kTwoH, potion));
    CHECK(C::Answers(m, kStam, skooma));
}

TEST_CASE("narcotic: with no hand need on, a narcotic scores as any row, bit for bit")
{
    std::mt19937 rng(69);
    const std::vector<std::uint16_t> cols{ kF2H, kFStam, kRH, C::kNarcoticCol };
    for (const auto g : { C::Grading::Graded, C::Grading::PresenceStrength }) {
        const C::Model m = Random(rng, cols, g);
        const auto t = C::MakeTick(m, NeedsOn({ { kStam, 0.7 }, { kCombat, 1.0 } }), {});
        CHECK_FALSE(t.hand);
        auto a = C::MakeAttr(g, kSkooma, {});
        REQUIRE(a.narcotic);
        const auto narc = C::NeedTerms(t, a);
        a.narcotic = false;
        const auto plain = C::NeedTerms(t, a);
        CHECK(narc.mu == plain.mu);
        CHECK(narc.var == plain.var);
    }
}

TEST_CASE("narcotic: its view is the tick with the hand needs off, exactly; other rows read the full tick")
{
    std::mt19937 rng(1218);
    const std::vector<std::uint16_t> cols{ kF2H, kFStam, kRH, C::kNarcoticCol, Jx(Col::fortify_combat_unarmed) };
    std::uniform_real_distribution<double> u(0.0, 1.0);
    for (const auto g : { C::Grading::Graded, C::Grading::Presence, C::Grading::PresenceStrength }) {
        for (int trial = 0; trial < 20; ++trial) {
            const C::Model m = Random(rng, cols, g);
            std::array<double, C::K> n{};
            for (std::size_t k = 0; k < C::K; ++k) n[k] = u(rng) < 0.3 ? u(rng) : 0.0;
            n[kTwoH] = 1.0;
            n[Ix(NeedId::hands_empty)] = u(rng) < 0.5 ? 1.0 : 0.0;
            std::array<double, C::K> off = n;
            for (std::size_t k = 0; k < C::K; ++k) {
                if (NeedScope::Hand(k)) off[k] = 0.0;
            }
            const auto t = C::MakeTick(m, n, {});
            const auto tOff = C::MakeTick(m, off, {});
            REQUIRE(t.hand);
            std::vector<C::SparseCol> cap;
            for (const auto j : cols) {
                if (u(rng) < 0.6) cap.emplace_back(j, 0.2 + u(rng));
            }
            cap.emplace_back(C::kNarcoticCol, 1.0);
            std::sort(cap.begin(), cap.end());
            const auto a = C::MakeAttr(g, cap, {});
            REQUIRE(a.narcotic);
            auto plainA = a;
            plainA.narcotic = false;
            const auto narc = C::NeedTerms(t, a);
            const auto ref = C::NeedTerms(tOff, plainA);
            CHECK(narc.mu == ref.mu);
            CHECK(narc.var == ref.var);
            // W = WN + WH, column by column
            for (std::size_t j = 0; j < C::J; ++j) {
                CHECK(t.W[j] == doctest::Approx(t.WN[j] + t.WH[j]));
                CHECK(t.Ws[j] == doctest::Approx(t.WsN[j] + t.WsH[j]));
            }
        }
    }
}

TEST_CASE("narcotic: a gap's variance is the variance of mu_i - mu_o, with the hand needs blind to the narcotic")
{
    std::mt19937 rng(424242);
    const std::vector<std::uint16_t> cols{ kF2H, kFStam, kRH, C::kNarcoticCol };
    std::uniform_real_distribution<double> u(0.0, 1.0);
    for (const auto g : { C::Grading::Graded, C::Grading::PresenceStrength }) {
        for (int trial = 0; trial < 30; ++trial) {
            const C::Model m = Random(rng, cols, g);
            std::array<double, C::K> n{};
            n[kTwoH] = 1.0;
            n[kStam] = u(rng);
            n[kCombat] = u(rng) < 0.5 ? 1.0 : 0.0;
            const auto t = C::MakeTick(m, n, {});
            auto make = [&](bool narcotic) {
                std::vector<C::SparseCol> cap;
                for (const auto j : { kF2H, kFStam, kRH }) {
                    if (u(rng) < 0.7) cap.emplace_back(j, 0.2 + u(rng));
                }
                if (narcotic) cap.emplace_back(C::kNarcoticCol, 1.0);
                std::sort(cap.begin(), cap.end());
                return C::MakeAttr(g, cap, {});
            };
            const bool ni = u(rng) < 0.6, no = u(rng) < 0.6;
            const auto ai = make(ni), ao = make(no);
            // brute force: every weight's variance times its coefficient in mu_i - mu_o
            auto coef = [&](const C::Attr& at, const std::vector<C::SparseCol>& block, std::size_t k, std::uint16_t j) {
                if (at.narcotic && NeedScope::Hand(k)) return 0.0;
                for (const auto& [c, v] : block) {
                    if (c == j) return v;
                }
                return 0.0;
            };
            double want = 0.3 + 0.2;   // the two b variances
            for (std::size_t k = 0; k < C::K; ++k) {
                if (n[k] == 0.0) continue;
                for (std::uint16_t j = 0; j < C::J; ++j) {
                    const double d = coef(ai, ai.a, k, j) - coef(ao, ao.a, k, j);
                    want += n[k] * n[k] * m.Th(k, j).var * d * d;
                    if (m.HasStrength()) {
                        const double ds = coef(ai, ai.s, k, j) - coef(ao, ao.s, k, j);
                        want += n[k] * n[k] * m.strength[k * C::J + j].var * ds * ds;
                    }
                }
            }
            INFO("narcotic i ", ni, ", o ", no);
            CHECK(C::DeltaVar(t, ai, ao, 0.3, 0.2) == doctest::Approx(want));
            CHECK(C::DeltaVar(C::GapVarOf(t), ai, ao, 0.3, 0.2) == doctest::Approx(want));
            // the belief table: the same gap, and a row's own variance is its score's
            C::BeliefTable table(t, 0.0);
            const auto ri = table.Add(ai, 0.0, 0.3);
            const auto ro = table.Add(ao, 0.0, 0.2);
            CHECK(table.DeltaVar(ri, ro) == doctest::Approx(want));
            C::RowExtra xi;
            xi.bVar = 0.3;
            CHECK(table.Var(ri) == doctest::Approx(C::Score(m, t, ai, xi, false).var));
            // no narcotic in the gap: the old sum, bit for bit
            if (!ni && !no) CHECK(C::DeltaVar(t, ai, ao, 0.3, 0.2) == C::DeltaVar(t.W, t.Ws, ai, ao, 0.3, 0.2));
        }
    }
}

TEST_CASE("narcotic: the update -- a Skooma pick moves no hand need's weight; a potion pick does")
{
    auto run = [](bool narcotic) {
        C::Model m = Flat();
        const auto t = C::MakeTick(m, NeedsOn({ { kTwoH, 1.0 }, { kStam, 0.8 } }), {});
        std::vector<C::Member> set(2);
        set[0].attr = C::MakeAttr(m.grading, narcotic ? kSkooma : kPotion, {});
        set[0].form = 0x57A7A;
        set[1].attr = C::MakeAttr(m.grading, std::vector<C::SparseCol>{ { kRH, 1.0 } }, {});
        set[1].form = 0x3EAE3;
        const auto res = C::Update(m, t, set, 0);
        CHECK(res.weightsMoved > 0);
        return m;
    };
    const C::Weight before{ 0.0, 0.09 };
    const C::Model drug = run(true);
    // a column only the narcotic carries: its hand row is not read, so not moved
    CHECK(drug.Th(kTwoH, kF2H).mu == before.mu);
    CHECK(drug.Th(kTwoH, kF2H).var == before.var);
    CHECK(drug.Th(kTwoH, kFStam).mu == before.mu);
    CHECK(drug.Th(kTwoH, kFStam).var == before.var);
    // the need that reads it learns
    CHECK(drug.Th(kStam, kFStam).mu > 0.0);
    CHECK(drug.Th(kStam, kF2H).mu > 0.0);
    // the other row's column: the hand row reads it and it was not picked
    CHECK(drug.Th(kTwoH, kRH).mu < 0.0);

    const C::Model potion = run(false);
    CHECK(potion.Th(kTwoH, kF2H).mu > 0.0);
    CHECK(potion.Th(kTwoH, kFStam).mu > 0.0);
    CHECK(potion.Th(kStam, kFStam).mu == doctest::Approx(drug.Th(kStam, kFStam).mu));
}

TEST_CASE("narcotic: the update's step is the gradient of ln P(chosen) (finite differences), hand need or not")
{
    std::mt19937 rng(9549);
    const std::vector<std::uint16_t> cols{ kF2H, kFStam, kRH, C::kNarcoticCol };
    std::uniform_real_distribution<double> u(0.0, 1.0);
    for (int trial = 0; trial < 12; ++trial) {
        const C::Model m0 = Random(rng, cols, C::Grading::Graded);
        const auto n = NeedsOn({ { kTwoH, 1.0 }, { kStam, 0.3 + 0.7 * u(rng) }, { kCombat, 1.0 } });
        std::vector<C::Member> set(4);
        for (std::size_t i = 0; i < set.size(); ++i) {
            std::vector<C::SparseCol> cap;
            for (const auto j : { kF2H, kFStam, kRH }) {
                if (u(rng) < 0.7) cap.emplace_back(j, 0.2 + u(rng));
            }
            if (i < 2) cap.emplace_back(C::kNarcoticCol, 1.0);   // two narcotics in the set
            std::sort(cap.begin(), cap.end());
            set[i].attr = C::MakeAttr(m0.grading, cap, {});
            set[i].form = 0x100 + static_cast<std::uint32_t>(i);
        }
        const std::size_t chosen = static_cast<std::size_t>(trial % 4);
        auto logp = [&](const C::Model& m) {
            const auto t = C::MakeTick(m, n, {});
            return std::log(C::Probabilities(m, t, set)[chosen]);
        };
        C::Model m1 = m0;
        (void)C::Update(m1, C::MakeTick(m0, n, {}), set, chosen);
        for (const std::size_t k : { kTwoH, kStam, kCombat }) {
            for (const auto j : { kF2H, kFStam, kRH }) {
                const double h = 1e-6;
                C::Model up = m0, dn = m0;
                up.Th(k, j).mu += h;
                dn.Th(k, j).mu -= h;
                const double fd = (logp(up) - logp(dn)) / (2 * h);   // = n_k * g
                const auto& w0 = m0.Th(k, j);
                const auto& w1 = m1.Th(k, j);
                // the step: mu' = mu + var' n_k g
                const double step = (w1.mu - w0.mu) / w1.var;
                INFO("need ", Needs::kNeeds[k].id, " col ", j, " chosen ", chosen);
                CHECK(step == doctest::Approx(fd).epsilon(1e-5).scale(1.0));
            }
        }
    }
}
