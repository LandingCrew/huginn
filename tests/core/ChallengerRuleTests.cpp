// Host tests for R9, the Bayesian challenger rule: core/ChallengerRule.h (the
// rule, z, the churn buckets), core/ChoiceBeliefs.h (sigma_Delta from one
// ranking run, shared weights cancelling) and the slot hold that applies it
// (core/SlotAllocCore.h, PASS 1c). The roadmap's "Done when": no swap-back on
// fixed beliefs, and churn bucketed on Delta / sigma_Delta.

#include "SlotAllocTestSupport.h"

#include "core/ChallengerRule.h"
#include "core/ChoiceBeliefs.h"
#include "core/ChoiceScore.h"
#include "core/SlotAllocCore.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using namespace Huginn::Core;
using namespace Huginn::Core::Challenger;
namespace C = Huginn::Core::Choice;
namespace SA = Huginn::Core::SlotAlloc;
namespace T = Huginn::Test;

namespace
{
    constexpr double kInf = std::numeric_limits<double>::infinity();
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

    /// A belief source with a fixed sigma_Delta per pair (symmetric), for the
    /// hold's named cases.
    class PairBeliefs final : public BeliefSource
    {
    public:
        void Set(std::uint32_t a, std::uint32_t b, double sd) { m_sd[{ std::min(a, b), std::max(a, b) }] = sd; }
        [[nodiscard]] double DeltaVar(std::uint32_t a, std::uint32_t b) const noexcept override
        {
            const auto it = m_sd.find({ std::min(a, b), std::max(a, b) });
            return it == m_sd.end() ? kNaN : it->second * it->second;
        }

    private:
        std::map<std::pair<std::uint32_t, std::uint32_t>, double> m_sd;
    };

    SA::SlotRec Regular()
    {
        SA::SlotRec s;
        s.classIndex = T::kRegular;
        s.regular = true;
        s.overrideAccept = 0;
        s.skipEquipped = false;
        return s;
    }

    SA::CandidateRec Cand(std::uint32_t id, double score, std::uint32_t row)
    {
        SA::CandidateRec c;
        c.formID = id;
        c.dedupKey = id;
        c.name = "C" + std::to_string(id);
        c.score = score;
        c.matchMask = 1u << T::kRegular;
        c.beliefRow = row;
        return c;
    }

    /// One Regular key seated on `holder`, the challenger ranked first.
    SA::Input HeldKey(double holderScore, double challengerScore, const BeliefSource* beliefs)
    {
        SA::Input in;
        in.nowNs = 5'000'000'000'000LL;
        in.slots = { Regular() };
        in.candidates = { Cand(2, challengerScore, 1), Cand(1, holderScore, 0) };
        in.settings.keepSlotPositions = true;
        in.settings.holdSeatedItems = true;
        in.settings.classDiscount = 1.0f;   // no class cap
        in.memory.seats[0] = 1;
        in.memory.lastPlaced[0] = 1;
        in.beliefs = beliefs;
        return in;
    }

    std::uint32_t ShownOn0(const SA::Input& in)
    {
        const auto out = SA::Allocate(in);
        return out.slots.empty() || out.slots[0].IsEmpty() ? 0 : in.candidates[out.slots[0].src].formID;
    }

    C::Model Blank()
    {
        C::Model m;
        m.theta.assign(C::K * C::J, C::Weight{ 0.0, 1.0 });
        m.covered = C::Weight{ 0.0, 1.0 };
        return m;
    }

    constexpr auto kHD = static_cast<std::size_t>(Needs::NeedId::health_deficit);
    constexpr auto kMD = static_cast<std::size_t>(Needs::NeedId::magicka_deficit);
    constexpr auto kRH = static_cast<std::uint16_t>(Effect::Col::restore_health);
    constexpr auto kRM = static_cast<std::uint16_t>(Effect::Col::restore_magicka);
    constexpr auto kOH = static_cast<std::uint16_t>(Effect::Col::overshoot_health);
}  // namespace

// =============================================================================
// The rule
// =============================================================================

TEST_CASE("challenger rule: z = Phi^-1(tau), clamped to [0.5, 0.999]")
{
    CHECK(ZForConfidence(0.5) == doctest::Approx(0.0).epsilon(1e-12));
    CHECK(ZForConfidence(0.8) == doctest::Approx(0.8416212335729143).epsilon(1e-12));
    CHECK(ZForConfidence(0.9) == doctest::Approx(1.2815515655446004).epsilon(1e-12));
    CHECK(ZForConfidence(0.975) == doctest::Approx(1.959963984540054).epsilon(1e-12));
    CHECK(ZForConfidence(0.999) == doctest::Approx(3.090232306167813).epsilon(1e-10));
    // Out of range: a probably-worse challenger is never let in (z >= 0).
    CHECK(ZForConfidence(0.1) == ZForConfidence(0.5));
    CHECK(ZForConfidence(1.0) == ZForConfidence(0.999));
    CHECK(ZForConfidence(kNaN) == ZForConfidence(kDefaultConfidence));
    CHECK(ZForConfidence(kInf) == ZForConfidence(kDefaultConfidence));
    CHECK(NormalCdf(ZForConfidence(0.8)) == doctest::Approx(0.8).epsilon(1e-12));
}

TEST_CASE("challenger rule: ln m clamped to [0, 5]")
{
    CHECK(ClampMinGap(0.0) == 0.0);
    CHECK(ClampMinGap(0.405) == 0.405);
    CHECK(ClampMinGap(-1.0) == 0.0);
    CHECK(ClampMinGap(99.0) == kMaxMinGap);
    CHECK(ClampMinGap(kNaN) == 0.0);
    CHECK(ClampMinGap(-kInf) == 0.0);
}

TEST_CASE("challenger rule: swap when mu_c - mu_i > ln m + z sigma_Delta")
{
    const double z = ZForConfidence(0.8);
    // Doc 9's three cases. A challenger barely ahead of a well-known item
    // stays out; two well-learned items with a real gap swap; a new item
    // (wide error bar) needs a bigger lead.
    CHECK_FALSE(Exceeds(0.05, 0.0, 0.2, 0.0, z));   // P = Phi(0.25) = 0.60
    CHECK(Exceeds(0.5, 0.0, 0.2, 0.0, z));          // P = Phi(2.5) = 0.99
    CHECK_FALSE(Exceeds(0.5, 0.0, 1.0, 0.0, z));    // P = Phi(0.5) = 0.69
    CHECK(Exceeds(0.9, 0.0, 1.0, 0.0, z));          // P = Phi(0.9) = 0.82
    // Any sign: only the difference counts.
    CHECK(Exceeds(-3.0 + 0.5, -3.0, 0.2, 0.0, z) == Exceeds(0.5, 0.0, 0.2, 0.0, z));
    // ln m adds to the line.
    CHECK(Exceeds(0.5, 0.0, 0.2, 0.0, z));
    CHECK_FALSE(Exceeds(0.5, 0.0, 0.2, 0.4, z));
    // A certain gap (sigma 0, ln m 0): any real lead, but not a tie.
    CHECK(Exceeds(1e-3, 0.0, 0.0, 0.0, z));
    CHECK_FALSE(Exceeds(0.0, 0.0, 0.0, 0.0, z));
    CHECK_FALSE(Exceeds(kHoldTieEpsilon * 0.5, 0.0, 0.0, 0.0, z));
    // -inf, NaN: never a swap.
    CHECK_FALSE(Exceeds(-kInf, -kInf, 0.3, 0.0, z));
    CHECK(Exceeds(0.0, -kInf, 0.3, 0.0, z));
    CHECK_FALSE(Exceeds(kNaN, 0.0, 0.3, 0.0, z));
    CHECK_FALSE(Exceeds(1.0, 0.0, kNaN, 0.0, z));
    CHECK(Threshold(0.5, 0.1, 2.0) == doctest::Approx(1.1));
    CHECK(SigmaDelta(0.25) == doctest::Approx(0.5));
    CHECK(SigmaDelta(-1e-18) == 0.0);
    CHECK(std::isnan(SigmaDelta(kNaN)));
}

TEST_CASE("challenger rule: never both ways -- a swap cannot be answered by a swap back")
{
    std::mt19937 rng(9);
    std::uniform_real_distribution<double> mu(-4.0, 4.0), sd(0.0, 2.0), gap(0.0, 0.5), tau(0.5, 0.999);
    int swaps = 0;
    for (int i = 0; i < 20000; ++i) {
        const double a = mu(rng), b = mu(rng), s = sd(rng), g = gap(rng), z = ZForConfidence(tau(rng));
        const bool ab = Exceeds(a, b, s, g, z), ba = Exceeds(b, a, s, g, z);
        CHECK_FALSE((ab && ba));
        swaps += ab || ba;
    }
    CHECK(swaps > 1000);   // the draw does produce swaps
}

// =============================================================================
// sigma_Delta from one ranking run: shared weights cancel
// =============================================================================

TEST_CASE("challenger rule: sigma_Delta -- what two items share cancels; disjoint items reach the bound")
{
    // Every other weight certain (variance 0), so each expected value below
    // names exactly the weights it reads.
    C::Model m = Blank();
    for (auto& w : m.theta) w.var = 0.0;
    m.Th(kHD, kRH) = { 1.5, 0.5 };
    m.Th(kMD, kRH) = { 0.0, 0.25 };
    m.Th(kHD, kOH) = { -0.5, 0.2 };
    m.Th(kMD, kRM) = { 1.0, 0.3 };
    m.covered = { -1.0, 0.4 };
    std::array<double, C::K> n{};
    n[kHD] = 0.9;
    n[kMD] = 0.5;
    const C::Tick t = C::MakeTick(m, n, {});
    const double wRH = 0.81 * 0.5 + 0.25 * 0.25, wOH = 0.81 * 0.2, wRM = 0.25 * 0.3;
    REQUIRE(t.W[kRH] == doctest::Approx(wRH));

    C::BeliefTable table(t, m.covered.var);
    // Two healing potions: the same column, different strength, each its own b.
    const auto minor = table.Add(C::MakeAttr(C::Grading::Graded, std::vector<C::SparseCol>{ { kRH, 0.3 } }, {}), 0.0, 0.04);
    const auto plentiful = table.Add(C::MakeAttr(C::Grading::Graded, std::vector<C::SparseCol>{ { kRH, 0.8 } }, {}), 0.0, 0.09);
    // A magicka potion: nothing in common with them.
    const auto magicka = table.Add(C::MakeAttr(C::Grading::Graded, std::vector<C::SparseCol>{ { kRM, 0.6 } }, {}), 0.0, 0.25);
    // A health potion with an overshoot cross-feature and a covered value.
    const auto over = table.Add(C::MakeAttr(C::Grading::Graded, std::vector<C::SparseCol>{ { kRH, 0.8 } },
                                    std::vector<C::SparseCol>{ { kOH, 0.5 } }), 0.6, 0.09);

    // The two healing potions: theta[., restore_health] enters only through
    // the strength difference (0.8 - 0.3)^2, not 0.8^2 + 0.3^2.
    const double dv = table.DeltaVar(plentiful, minor);
    CHECK(dv == doctest::Approx(0.5 * 0.5 * wRH + 0.09 + 0.04));
    CHECK(table.DeltaVar(minor, plentiful) == dv);   // symmetric
    // Below the naive sqrt(sigma_c^2 + sigma_i^2), which counts the shared
    // weight twice (doc 9: "would make similar items swap too rarely"): its
    // theta part is 0.25 / 0.73 of the bound's; the b's are the same.
    const double bound = table.Var(plentiful) + table.Var(minor);
    CHECK(table.Var(plentiful) == doctest::Approx(0.64 * wRH + 0.09));
    CHECK(table.Var(minor) == doctest::Approx(0.09 * wRH + 0.04));
    CHECK(dv < bound);
    CHECK(dv - 0.13 == doctest::Approx((bound - 0.13) * 0.25 / 0.73));
    // Nothing shared: the bound is reached exactly.
    CHECK(table.DeltaVar(magicka, plentiful) == doctest::Approx(table.Var(magicka) + table.Var(plentiful)));
    CHECK(table.Var(magicka) == doctest::Approx(0.36 * wRM + 0.25));
    // covered enters through its difference too; the cross-feature column.
    CHECK(table.DeltaVar(over, plentiful) == doctest::Approx(0.25 * wOH + 0.36 * 0.4 + 0.09 + 0.09));
    // Rows with no b key keep independent b's, even against themselves:
    // 2 var(b). Out of range: NaN.
    CHECK(table.DeltaVar(minor, minor) == doctest::Approx(0.08));
    CHECK(std::isnan(table.DeltaVar(minor, 99)));
    // Two stacks of ONE form (another uniqueID or temper) read one b, keyed
    // by form: it cancels like a shared weight. The same attributes: 0.
    const auto stackA = table.Add(C::MakeAttr(C::Grading::Graded, std::vector<C::SparseCol>{ { kRH, 0.3 } }, {}), 0.0, 0.04, 0x1234);
    const auto stackB = table.Add(C::MakeAttr(C::Grading::Graded, std::vector<C::SparseCol>{ { kRH, 0.3 } }, {}), 0.0, 0.04, 0x1234);
    CHECK(table.DeltaVar(stackA, stackB) == doctest::Approx(0.0));
    // A tempered stack (stronger): only the strength difference is left.
    const auto tempered = table.Add(C::MakeAttr(C::Grading::Graded, std::vector<C::SparseCol>{ { kRH, 0.5 } }, {}), 0.0, 0.04, 0x1234);
    CHECK(table.DeltaVar(tempered, stackA) == doctest::Approx(0.2 * 0.2 * wRH));
    // A favorite stack reads b's life with the favorite multiplier, so its
    // variance differs: one b read twice is perfectly correlated, the gap's
    // b part is (sd - sd')^2 = (0.3 - 0.2)^2.
    const auto favorite = table.Add(C::MakeAttr(C::Grading::Graded, std::vector<C::SparseCol>{ { kRH, 0.3 } }, {}), 0.0, 0.09, 0x1234);
    CHECK(table.DeltaVar(favorite, stackA) == doctest::Approx(0.01));
    CHECK(table.DeltaVar(stackA, favorite) == table.DeltaVar(favorite, stackA));
    // Another form keeps its own b: both variances add.
    const auto other = table.Add(C::MakeAttr(C::Grading::Graded, std::vector<C::SparseCol>{ { kRH, 0.3 } }, {}), 0.0, 0.04, 0x5678);
    CHECK(table.DeltaVar(other, stackA) == doctest::Approx(0.08));
    // A row's own sigma^2 does not read the key.
    CHECK(table.Var(stackA) == doctest::Approx(table.Var(minor)));
    CHECK(std::isnan(table.Var(99)));

    // Each row's own sigma^2 is RowScore::var -- the table and the ranking
    // agree on what a belief is.
    for (const auto r : { minor, plentiful, magicka, over }) {
        C::RowExtra x;
        x.covered = table.At(r).covered;
        x.bVar = table.At(r).bVar;
        CHECK(table.Var(r) == doctest::Approx(C::Score(m, t, table.At(r).attr, x).var).epsilon(1e-12));
    }
}

TEST_CASE("challenger rule: sigma_Delta matches a dense brute force, presence+strength and recent included")
{
    std::mt19937 rng(17);
    std::uniform_real_distribution<double> u(0.0, 1.0);
    C::Model m;
    m.grading = C::Grading::PresenceStrength;
    m.theta.assign(C::K * C::J, C::Weight{ 0.0, 0.0 });
    m.strength.assign(C::K * C::J, C::Weight{ 0.0, 0.0 });
    const std::uint16_t cols[] = { kRH, kRM, kOH, 7, 40, 41, 120 };
    const std::size_t needs[] = { kHD, kMD, 3, 11 };
    for (const auto k : needs) {
        for (const auto j : cols) {
            m.Th(k, j) = { u(rng) - 0.5, u(rng) };
            m.strength[k * C::J + j] = { u(rng) - 0.5, u(rng) * 0.5 };
        }
    }
    C::RecentRow rr;
    rr.col = kRH;
    rr.tau = 30.0;
    rr.theta.assign(C::J, C::Weight{ 0.0, 0.0 });
    rr.strength.assign(C::J, C::Weight{ 0.0, 0.0 });
    rr.theta[kRH] = { 0.3, 0.7 };
    rr.strength[kRM] = { 0.1, 0.2 };
    m.recent.push_back(rr);
    m.covered = { -0.5, 0.35 };
    std::array<double, C::K> n{};
    for (const auto k : needs) n[k] = u(rng);
    const std::vector<double> r{ 0.6 };
    const C::Tick t = C::MakeTick(m, n, r);

    C::BeliefTable table(t, m.covered.var);
    for (int i = 0; i < 12; ++i) {
        std::vector<C::SparseCol> cap, cross;
        for (const auto j : cols) {
            if (u(rng) < 0.45) cap.emplace_back(j, std::round(u(rng) * 100.0) / 100.0);
        }
        if (u(rng) < 0.3) cross.emplace_back(kOH, u(rng));
        table.Add(C::MakeAttr(m.grading, cap, cross), u(rng) < 0.3 ? u(rng) : 0.0, 0.25 * u(rng));
    }
    // Dense: d_j over every column of both blocks, against the posterior
    // variance of each weight as MakeTick sums it.
    auto dense = [&](std::uint32_t a, std::uint32_t b) {
        std::array<double, C::J> da{}, ds{};
        for (const auto& [j, v] : table.At(a).attr.a) da[j] += v;
        for (const auto& [j, v] : table.At(b).attr.a) da[j] -= v;
        for (const auto& [j, v] : table.At(a).attr.s) ds[j] += v;
        for (const auto& [j, v] : table.At(b).attr.s) ds[j] -= v;
        double var = table.At(a).bVar + table.At(b).bVar;
        for (std::size_t j = 0; j < C::J; ++j) {
            double wj = 0.0, wsj = 0.0;
            for (std::size_t k = 0; k < C::K; ++k) {
                wj += n[k] * n[k] * m.Th(k, j).var;
                wsj += n[k] * n[k] * m.strength[k * C::J + j].var;
            }
            wj += r[0] * r[0] * rr.theta[j].var;
            wsj += r[0] * r[0] * rr.strength[j].var;
            var += da[j] * da[j] * wj + ds[j] * ds[j] * wsj;
        }
        const double dc = table.At(a).covered - table.At(b).covered;
        return var + dc * dc * m.covered.var;
    };
    for (std::uint32_t a = 0; a < table.Size(); ++a) {
        for (std::uint32_t b = 0; b < table.Size(); ++b) {
            CHECK(table.DeltaVar(a, b) == doctest::Approx(dense(a, b)).epsilon(1e-12));
            // The bound: sigma_Delta^2 <= 2 (sigma_a^2 + sigma_b^2) always
            // ((x - y)^2 <= 2x^2 + 2y^2), and <= sigma_a^2 + sigma_b^2 when
            // the rows share no column.
            CHECK(table.DeltaVar(a, b) <= 2.0 * (table.Var(a) + table.Var(b)) + 1e-12);
        }
    }
}

// =============================================================================
// The hold applies it
// =============================================================================

TEST_CASE("challenger rule: the hold uses sigma_Delta with beliefs, the fixed margin without")
{
    // Challenger 0.3 ahead of the seated holder.
    PairBeliefs narrow;
    narrow.Set(0, 1, 0.2);   // line 0.84 * 0.2 = 0.17: the challenger clears it
    PairBeliefs wide;
    wide.Set(0, 1, 0.5);     // line 0.42: it does not

    // No beliefs (the fallback ranking): ln(1 + 0.5) = 0.405 > 0.3, the holder holds.
    CHECK(ShownOn0(HeldKey(-1.0, -0.7, nullptr)) == 1);
    CHECK(ShownOn0(HeldKey(-1.0, -0.7, &narrow)) == 2);
    CHECK(ShownOn0(HeldKey(-1.0, -0.7, &wide)) == 1);

    // The give-way records sigma_Delta; the fixed margin records < 0.
    {
        const auto in = HeldKey(-1.0, -0.7, &narrow);
        const auto out = SA::Allocate(in);
        bool seen = false;
        for (const auto& e : out.events) {
            if (e.kind != SA::EventKind::HoldGaveWay) continue;
            seen = true;
            CHECK(e.sd == doctest::Approx(0.2));
            CHECK(e.b == 1);   // holder: candidate index 1
            CHECK(e.c == 0);
        }
        CHECK(seen);
    }
    {
        const auto in = HeldKey(-1.0, 0.0, nullptr);
        const auto out = SA::Allocate(in);
        bool seen = false;
        for (const auto& e : out.events) {
            if (e.kind == SA::EventKind::HoldGaveWay) {
                seen = true;
                CHECK(e.sd < 0.0);
            }
        }
        CHECK(seen);
    }

    // A pair without a belief (rows of another run: NaN) falls back to the margin.
    PairBeliefs none;
    CHECK(ShownOn0(HeldKey(-1.0, -0.7, &none)) == 1);
    CHECK(ShownOn0(HeldKey(-1.0, -0.5, &none)) == 2);   // 0.5 > 0.405
    // One row without a belief row: the margin.
    {
        auto in = HeldKey(-1.0, -0.7, &narrow);
        in.candidates[0].beliefRow = SA::kNone;
        CHECK(ShownOn0(in) == 1);
    }

    // tau and ln m from the settings.
    {
        auto in = HeldKey(-1.0, -0.7, &narrow);
        in.settings.challengerConfidence = 0.99f;   // z 2.33: line 0.47
        CHECK(ShownOn0(in) == 1);
        in.settings.challengerConfidence = 0.5f;    // z 0: any lead
        CHECK(ShownOn0(in) == 2);
        in.settings.challengerMinGap = 0.35f;       // ln m 0.35 > 0.3
        CHECK(ShownOn0(in) == 1);
    }

    // The hold switch still rules: off, the fill alone decides (rank order).
    {
        auto in = HeldKey(-1.0, -0.7, &wide);
        in.settings.holdSeatedItems = false;
        CHECK(ShownOn0(in) == 2);
    }
}

TEST_CASE("challenger rule: the fixed-margin path is the R8 hold, bit for bit (no beliefs given)")
{
    // The golden tests replay recorded pages with no beliefs; here: a run of
    // synthetic snapshots where beliefRow is set on every row but no table is
    // given must equal the run with no rows at all.
    T::SyntheticGenerator gen(4242, T::SyntheticSpec{ .exoticSettings = true });
    for (int s = 0; s < 300; ++s) {
        const auto settings = gen.RandomSettings();
        const auto layout = gen.RandomLayout();
        auto in = gen.Next(settings, layout, SA::PageMemory{}, true);
        const auto a = SA::Allocate(in);
        for (std::uint32_t i = 0; i < in.candidates.size(); ++i) in.candidates[i].beliefRow = i;
        const auto b = SA::Allocate(in);
        CHECK(T::DiffOutputs(in, a, b).empty());
    }
}

// =============================================================================
// No swap-back on fixed beliefs
// =============================================================================

namespace
{
    /// A random page whose scores and beliefs never change, run pass after
    /// pass with the seating memory carried over, as the game runs it when
    /// nothing in the world moves.
    struct FixedWorld
    {
        SA::Input in;
        C::BeliefTable table;
    };

    /// `uniqueKeys` false (0.24.6): rows may share a dedup key (the
    /// generator's two stacks of one form drawn twice) and a name (its "Twin"
    /// rows) -- the worlds R9's verifier saw churn on before the allocation
    /// gave every key one owner (Engine::MarkShadowed) and the hold deduped
    /// its owners by name.
    FixedWorld MakeWorld(std::mt19937& rng, T::SyntheticGenerator& gen, bool uniqueKeys = true)
    {
        std::uniform_real_distribution<double> u(0.0, 1.0);
        C::Model m;
        m.theta.assign(C::K * C::J, C::Weight{ 0.0, 0.0 });
        const std::uint16_t cols[] = { kRH, kRM, kOH, 7, 40, 41 };
        const std::size_t needs[] = { kHD, kMD, 3 };
        for (const auto k : needs) {
            for (const auto j : cols) m.Th(k, j) = { 0.0, 0.05 + u(rng) };
        }
        m.covered = { 0.0, 0.2 + u(rng) };
        std::array<double, C::K> n{};
        for (const auto k : needs) n[k] = u(rng);
        const C::Tick t = C::MakeTick(m, n, {});

        FixedWorld w{ {}, C::BeliefTable(t, m.covered.var) };
        auto settings = gen.RandomSettings();
        settings.keepSlotPositions = true;
        settings.holdSeatedItems = true;
        settings.challengerConfidence = static_cast<float>(0.5 + 0.49 * u(rng));
        settings.challengerMinGap = u(rng) < 0.5 ? 0.0f : static_cast<float>(0.3 * u(rng));
        auto& in = w.in;
        in.settings = settings;
        in.slots = gen.RandomLayout();
        in.nowNs = 1'000'000'000'000LL;
        // The default: every dedup key and name unique, the worlds R9 was
        // judged on. Until 0.24.6 two candidates sharing a key made the
        // seat-owner lookup (first match) read a taken key as free, and the
        // page could churn with nothing moving; the duplicate-key variant
        // (below) now settles too.
        const int wanted = gen.Int(2, 30);
        std::set<std::uint64_t> keys;
        std::set<std::string> names;
        for (int tries = 0; static_cast<int>(in.candidates.size()) < wanted && tries < 400; ++tries) {
            auto c = gen.RandomCandidate();
            if (uniqueKeys && (keys.contains(c.dedupKey) || names.contains(c.name))) continue;
            keys.insert(c.dedupKey);
            names.insert(c.name);
            // (R10: no wildcard flag on a row any more; the input pins and rolls none.)
            // Scores close together, so the line decides often: a spread of
            // about one sigma_Delta.
            c.score = std::normal_distribution<double>(-1.0, 0.6)(rng);
            std::vector<C::SparseCol> cap;
            for (const auto j : cols) {
                if (u(rng) < 0.35) cap.emplace_back(j, u(rng));
            }
            c.beliefRow = w.table.Add(C::MakeAttr(C::Grading::Graded, cap, {}), u(rng) < 0.2 ? u(rng) : 0.0,
                0.01 + 0.25 * u(rng));
            in.candidates.push_back(std::move(c));
        }
        std::stable_sort(in.candidates.begin(), in.candidates.end(),
            [](const SA::CandidateRec& a, const SA::CandidateRec& b) { return a.score > b.score; });
        const int count = static_cast<int>(in.candidates.size());
        // The page as the beliefs before these ones left it: random items
        // seated, so the hold has holders to judge (with an empty memory the
        // first fill seats the best items and nothing is ever challenged).
        for (std::size_t j = 0; j < in.slots.size() && j < SA::kMaxSlots; ++j) {
            if (u(rng) < 0.8) {
                const auto& c = in.candidates[static_cast<std::size_t>(gen.Int(0, count - 1))];
                in.memory.seats[j] = c.dedupKey;
                in.memory.lastPlaced[j] = c.dedupKey;
            }
        }
        return w;
    }

    struct SwapBackCount
    {
        int giveWays = 0;
        int swapBacks = 0;       // a give-way that undoes an earlier one (holder and challenger reversed)
        int lateGiveWays = 0;    // give-ways in the last passes: the page has not settled
    };

    /// Runs `passes` allocations of one fixed world with `policy`, carrying
    /// the memory, and counts the give-ways that reverse an earlier one.
    /// `withBeliefs` false: the hold's fixed margin, ln(1 + fChallengerMargin)
    /// (the fallback ranking's path), on the same worlds.
    template <class Policy>
    SwapBackCount RunFixed(FixedWorld& w, const Policy& policy, int passes, std::mt19937& rng, bool withBeliefs = true)
    {
        SwapBackCount r;
        std::set<std::pair<std::uint32_t, std::uint32_t>> beaten;   // (winner row, loser row): candidate indices, fixed
        SA::Input in = w.in;
        in.beliefs = withBeliefs ? &w.table : nullptr;
        std::uniform_int_distribution<int> dt(0, 30);
        for (int p = 0; p < passes; ++p) {
            in.nowNs += static_cast<std::int64_t>(dt(rng)) * 100'000'000LL;   // 0-3 s
            const auto out = SA::Allocate(in, policy);
            for (const auto& e : out.events) {
                if (e.kind != SA::EventKind::HoldGaveWay) continue;
                const std::uint32_t holder = e.b;
                const std::uint32_t challenger = e.c;
                ++r.giveWays;
                if (p >= passes - 3) ++r.lateGiveWays;
                if (beaten.contains({ holder, challenger })) ++r.swapBacks;
                beaten.insert({ challenger, holder });
            }
            in.memory = out.memory;
            in.generationMatches = out.generationMatches;
        }
        return r;
    }

    /// The effect repeat discount's cluster order, written out plainly from
    /// its rule (0.24.61; core/SlotAllocCore.h DecideEffectTerms), for the
    /// property test to check the engine against: the history it keeps
    /// (`ref`), the absence window, the page's seats for rows new to it, the
    /// tiers against the best row below. Returns each candidate's expected
    /// place in its cluster (kNone for a row with none). Unique dedup keys,
    /// finite scores (the property test's worlds).
    struct RefPlace
    {
        std::uint64_t key = 0;
        std::uint32_t cluster = 0;
        std::int64_t seen = 0;
    };
    std::vector<std::uint32_t> ReferenceRanks(const SA::Input& in, const SA::LogScorePolicy& policy,
        std::vector<RefPlace>& ref)
    {
        const auto& c = in.candidates;
        const std::int64_t window =
            static_cast<std::int64_t>(std::max(10.0, static_cast<double>(in.settings.homeKeyMemorySec)) * 1.0e9);
        auto rankedRow = [&](std::uint64_t key) -> int {
            for (std::size_t i = 0; i < c.size(); ++i) {
                if (!c[i].isRememberedOnly && c[i].effectKey != 0 && c[i].dedupKey == key) return static_cast<int>(i);
            }
            return -1;
        };
        std::vector<RefPlace> list;
        std::vector<int> rowAt;
        std::set<std::uint64_t> taken;   // keys of the list's ranked rows
        std::set<std::uint64_t> seen;
        if (in.generationMatches) {
            for (const auto& e : ref) {
                if (!seen.insert(e.key).second) continue;
                const int r = rankedRow(e.key);
                if (r < 0) {
                    if (in.nowNs - e.seen <= window) {
                        list.push_back(e);
                        rowAt.push_back(-1);
                    }
                } else if (c[static_cast<std::size_t>(r)].effectKey == e.cluster && !taken.contains(e.key)) {
                    list.push_back({ e.key, e.cluster, in.nowNs });
                    rowAt.push_back(r);
                    taken.insert(e.key);
                }
            }
            std::array<std::size_t, SA::kMaxSlots> order{};
            const std::size_t n = SA::PriorityOrder(in.slots, order);
            for (std::size_t k = 0; k < n; ++k) {
                const std::uint64_t key = in.memory.seats[order[k]];
                const int r = key == 0 ? -1 : rankedRow(key);
                if (r < 0 || taken.contains(key)) continue;
                list.push_back({ key, c[static_cast<std::size_t>(r)].effectKey, in.nowNs });
                rowAt.push_back(r);
                taken.insert(key);
            }
        }
        std::vector<int> fresh;
        for (std::size_t i = 0; i < c.size(); ++i) {
            if (c[i].isRememberedOnly || c[i].effectKey == 0 || taken.contains(c[i].dedupKey)) continue;
            fresh.push_back(static_cast<int>(i));
        }
        std::stable_sort(fresh.begin(), fresh.end(), [&](int a, int b) {
            return c[static_cast<std::size_t>(a)].score > c[static_cast<std::size_t>(b)].score;
        });
        for (const int r : fresh) {
            list.push_back({ c[static_cast<std::size_t>(r)].dedupKey, c[static_cast<std::size_t>(r)].effectKey, in.nowNs });
            rowAt.push_back(r);
        }

        std::vector<std::uint32_t> rank(c.size(), SA::kNone);
        std::set<std::uint32_t> clusters;
        for (const auto& e : list) clusters.insert(e.cluster);
        const std::size_t free = std::max<std::uint32_t>(in.settings.effectFree, 1u);
        for (const std::uint32_t k : clusters) {
            std::vector<std::size_t> pos;
            std::vector<int> rows;
            for (std::size_t q = 0; q < list.size(); ++q) {
                if (list[q].cluster == k && rowAt[q] >= 0) {
                    pos.push_back(q);
                    rows.push_back(rowAt[q]);
                }
            }
            auto score = [&](int r) { return c[static_cast<std::size_t>(r)].score; };
            std::size_t top = 0;
            std::size_t size = std::min(free, rows.size());
            while (top < rows.size()) {
                const std::size_t end = top + size;
                while (true) {
                    // The best below the tier (the first of the highest), the
                    // weakest in it (the last of the lowest).
                    int best = -1;
                    for (std::size_t b = end; b < rows.size(); ++b) {
                        if (best < 0 || score(rows[b]) > score(rows[static_cast<std::size_t>(best)])) best = static_cast<int>(b);
                    }
                    std::size_t weakest = top;
                    for (std::size_t w = top; w < end; ++w) {
                        if (score(rows[w]) <= score(rows[weakest])) weakest = w;
                    }
                    if (best < 0 || !policy.LeadExceeds(score(rows[static_cast<std::size_t>(best)]), score(rows[weakest]))) break;
                    const int up = rows[static_cast<std::size_t>(best)];
                    const int down = rows[weakest];
                    rows.erase(rows.begin() + best);
                    rows[weakest] = up;
                    rows.insert(rows.begin() + static_cast<std::ptrdiff_t>(end), down);
                }
                top = end;
                size = 1;
            }
            for (std::size_t q = 0; q < rows.size(); ++q) {
                rank[static_cast<std::size_t>(rows[q])] = static_cast<std::uint32_t>(q);
                list[pos[q]] = { c[static_cast<std::size_t>(rows[q])].dedupKey, k, in.nowNs };
            }
        }
        ref = std::move(list);
        return rank;
    }

    /// Thompson-style sampling, the rule doc 9 rules out for flicker: each
    /// comparison draws the gap from its posterior, so the same beliefs can
    /// answer yes, then no. The contrast that shows the property test can see
    /// a swap-back when there is one.
    struct SampledPolicy : SA::LogScorePolicy
    {
        std::mt19937* rng = nullptr;
        [[nodiscard]] bool ExceedsBelief(Score c, Score h, double sigmaDelta) const
        {
            const double draw = std::normal_distribution<double>(c - h, sigmaDelta)(*rng);
            return draw > minGap;
        }
    };
}  // namespace

TEST_CASE("challenger rule: no swap-back on fixed beliefs (property test over random pages)")
{
    std::mt19937 rng(20261029);
    T::SyntheticGenerator gen(77, T::SyntheticSpec{ .exoticSettings = true, .formPool = 40, .maxCandidates = 30 });
    int worlds = 0, giveWays = 0, unsettled = 0;
    for (int s = 0; s < 600; ++s) {
        FixedWorld w = MakeWorld(rng, gen);
        const auto policy = SA::LogScorePolicy::From(w.in.settings);
        const auto r = RunFixed(w, policy, 12, rng);
        INFO("world " << s);
        CHECK(r.swapBacks == 0);
        giveWays += r.giveWays;
        unsettled += r.lateGiveWays > 0;
        ++worlds;
    }
    // The worlds exercise the rule (give-ways happen), and every one settles:
    // with nothing moving, no key changes hands in the last three passes.
    // Evidence for the algebra in ChallengerRule.h, not the proof: it counts
    // direct (holder, challenger) reversals, not longer cycles, and settling
    // holds on unique dedup keys (MakeWorld) -- see the note there.
    MESSAGE("fixed beliefs: " << giveWays << " give-ways in " << worlds << " worlds, no swap-back");
    CHECK(worlds == 600);
    CHECK(giveWays > 200);
    CHECK(unsettled == 0);
}

TEST_CASE("slot hold: pages with duplicate dedup keys and names settle, under the challenger rule and the fixed margin")
{
    // R9's verifier: with two rows of one dedup key the seat-owner lookups
    // (the hold's owners and guests, the wildcard seat's owner) took the
    // first match while the fill could place the other, so a taken key read
    // as free -- worlds that never settled (HoldGaveWay every pass with no
    // visible change, A->B->A bounces) on both hold paths. 0.24.6: a key
    // names one row (the first ranked one; the rest are shadowed and never
    // placed), and the hold dedups its owners by name. The same worlds as
    // the property test above, duplicates kept.
    for (const bool withBeliefs : { true, false }) {
        std::mt19937 rng(20261030);
        T::SyntheticGenerator gen(78, T::SyntheticSpec{ .exoticSettings = true, .formPool = 12, .maxCandidates = 30 });
        int worlds = 0, giveWays = 0, unsettled = 0, swapBacks = 0, withDuplicates = 0;
        for (int s = 0; s < 600; ++s) {
            FixedWorld w = MakeWorld(rng, gen, /*uniqueKeys=*/false);
            std::set<std::uint64_t> keys;
            bool dup = false;
            for (const auto& c : w.in.candidates) dup = !keys.insert(c.dedupKey).second || dup;
            withDuplicates += dup ? 1 : 0;
            const auto policy = SA::LogScorePolicy::From(w.in.settings);
            const auto r = RunFixed(w, policy, 12, rng, withBeliefs);
            INFO("world " << s << " beliefs " << withBeliefs);
            CHECK(r.lateGiveWays == 0);
            giveWays += r.giveWays;
            swapBacks += r.swapBacks;
            unsettled += r.lateGiveWays > 0;
            ++worlds;
        }
        const std::string path = withBeliefs ? "challenger rule" : "fixed margin";
        MESSAGE(path << ", duplicate keys: " << giveWays
                << " give-ways in " << worlds << " worlds (" << withDuplicates << " with a duplicate key), "
                << unsettled << " unsettled, " << swapBacks << " swap-backs");
        CHECK(withDuplicates > 400);
        CHECK(giveWays > 100);
        CHECK(unsettled == 0);
        CHECK(swapBacks == 0);
    }
}

TEST_CASE("challenger rule: the property test sees swap-backs under per-pass sampling (contrast)")
{
    std::mt19937 rng(20261029);
    T::SyntheticGenerator gen(77, T::SyntheticSpec{ .exoticSettings = true, .formPool = 40, .maxCandidates = 30 });
    std::mt19937 draws(5);
    int swapBacks = 0;
    for (int s = 0; s < 600; ++s) {
        FixedWorld w = MakeWorld(rng, gen);
        SampledPolicy policy;
        static_cast<SA::LogScorePolicy&>(policy) = SA::LogScorePolicy::From(w.in.settings);
        policy.rng = &draws;
        swapBacks += RunFixed(w, policy, 12, rng).swapBacks;
    }
    MESSAGE("per-pass sampling: " << swapBacks << " swap-backs on the same worlds");
    CHECK(swapBacks > 20);
}

TEST_CASE("challenger rule: a swap is never answered by a swap back, named case")
{
    // One key; the challenger clears the line, takes the key, and on every
    // later pass the old holder -- now the challenger -- is behind and stays
    // out, however long the beliefs stand.
    PairBeliefs b;
    b.Set(0, 1, 0.3);
    auto in = HeldKey(-1.0, -0.6, &b);   // 0.4 > 0.84 * 0.3 = 0.25
    // Candidate order is the rank order: the holder (form 1) is second.
    for (int p = 0; p < 20; ++p) {
        in.nowNs += 1'000'000'000LL;
        const auto out = SA::Allocate(in);
        REQUIRE_FALSE(out.slots.empty());
        CHECK(in.candidates[out.slots[0].src].formID == 2);
        in.memory = out.memory;
    }
}

// =============================================================================
// Churn telemetry on Delta / sigma_Delta
// =============================================================================

TEST_CASE("challenger rule: churn buckets on Delta / sigma_Delta")
{
    using B = DeltaSdBucket;
    CHECK(BucketDeltaSd(1.0, std::nullopt, 0.5) == B::Gone);
    CHECK(BucketDeltaSd(1.0, std::nullopt, std::nullopt) == B::Gone);
    CHECK(BucketDeltaSd(1.0, kUnrankedScore, 0.5) == B::Above4);   // as the ratio buckets' "<= 0"
    CHECK(BucketDeltaSd(1.0, 0.0, std::nullopt) == B::NoSd);
    CHECK(BucketDeltaSd(1.0, 0.0, kNaN) == B::NoSd);
    CHECK(BucketDeltaSd(-0.1, 0.0, 0.5) == B::Below0);
    CHECK(BucketDeltaSd(kNaN, 0.0, 0.5) == B::Below0);
    // Edges at 0.5, 1, 2, 4 sigma_Delta, any sign of the scores.
    CHECK(BucketDeltaSd(-2.0 + 0.0, -2.0, 0.5) == B::Below05);
    CHECK(BucketDeltaSd(-2.0 + 0.2499, -2.0, 0.5) == B::Below05);
    CHECK(BucketDeltaSd(-2.0 + 0.25, -2.0, 0.5) == B::Below1);
    CHECK(BucketDeltaSd(-2.0 + 0.4999, -2.0, 0.5) == B::Below1);
    CHECK(BucketDeltaSd(-2.0 + 0.5, -2.0, 0.5) == B::Below2);
    CHECK(BucketDeltaSd(-2.0 + 1.0, -2.0, 0.5) == B::Below4);
    CHECK(BucketDeltaSd(-2.0 + 1.9999, -2.0, 0.5) == B::Below4);
    CHECK(BucketDeltaSd(-2.0 + 2.0, -2.0, 0.5) == B::Above4);
    // A certain gap.
    CHECK(BucketDeltaSd(0.1, 0.0, 0.0) == B::Above4);
    CHECK(BucketDeltaSd(0.0, 0.0, 0.0) == B::Below05);
    // Names, for the heartbeat.
    CHECK(std::string(DeltaSdBucketName(B::Below05)) == "<0.5");
    CHECK(std::string(DeltaSdBucketName(B::Above4)) == ">=4");
    CHECK(std::string(DeltaSdBucketName(B::NoSd)) == "nosd");
}

TEST_CASE("challenger rule: under the line -- the changes the rule would not have let through")
{
    const double z = ZForConfidence(0.8);
    CHECK(UnderLine(0.2, 0.0, 0.5, 0.0, z));          // 0.2 <= 0.42
    CHECK_FALSE(UnderLine(0.5, 0.0, 0.5, 0.0, z));
    CHECK(UnderLine(-0.5, 0.0, 0.5, 0.0, z));         // worse: under
    CHECK(UnderLine(0.5, 0.0, 0.5, 0.2, z));          // ln m raises the line
    CHECK_FALSE(UnderLine(0.2, std::nullopt, 0.5, 0.0, z));     // gone
    CHECK_FALSE(UnderLine(0.2, kUnrankedScore, 0.5, 0.0, z));   // unranked incumbent
    CHECK_FALSE(UnderLine(0.2, 0.0, std::nullopt, 0.0, z));     // no belief
    // The hold's own test and the line agree: through the hold means not under.
    std::mt19937 rng(3);
    std::uniform_real_distribution<double> mu(-3.0, 3.0), sd(0.0, 1.5);
    for (int i = 0; i < 5000; ++i) {
        const double a = mu(rng), b = mu(rng), s = sd(rng);
        CHECK(UnderLine(a, b, s, 0.0, z) == !Exceeds(a, b, s, 0.0, z));
    }
}

// =============================================================================
// bTestAllChallengers (0.24.13): every challenger in rank order, or the best
// =============================================================================

namespace
{
    /// One Regular key seated on form 1 (row 0, score -1.0); form 2 ranks
    /// first, form 3 second.
    SA::Input HeldKeyTwo(double best, double second, const BeliefSource* beliefs, bool testAll)
    {
        SA::Input in;
        in.nowNs = 5'000'000'000'000LL;
        in.slots = { Regular() };
        in.candidates = { Cand(2, best, 1), Cand(3, second, 2), Cand(1, -1.0, 0) };
        in.settings.keepSlotPositions = true;
        in.settings.holdSeatedItems = true;
        in.settings.classDiscount = 1.0f;   // no class cap
        in.settings.testAllChallengers = testAll;
        in.memory.seats[0] = 1;
        in.memory.lastPlaced[0] = 1;
        in.beliefs = beliefs;
        return in;
    }
}

TEST_CASE("bTestAllChallengers: a certain second-best challenger takes the key when the uncertain best misses")
{
    // The best (-0.5, +0.5) is uncertain: sd 1.0, line 0.84. The second
    // (-0.7, +0.3) is sure: sd 0.1, line 0.084.
    PairBeliefs b;
    b.Set(0, 1, 1.0);
    b.Set(0, 2, 0.1);
    CHECK(ShownOn0(HeldKeyTwo(-0.5, -0.7, &b, false)) == 1);   // off: the best only, and it misses
    CHECK(ShownOn0(HeldKeyTwo(-0.5, -0.7, &b, true)) == 3);    // on: the second clears the line
    {
        const auto in = HeldKeyTwo(-0.5, -0.7, &b, true);
        const auto out = SA::Allocate(in);
        int seen = 0;
        for (const auto& e : out.events) {
            if (e.kind != SA::EventKind::HoldGaveWay) continue;
            ++seen;
            CHECK(e.b == 2);   // holder: candidate index 2
            CHECK(e.c == 1);   // the second-ranked row
            CHECK(e.d == 1);   // one higher challenger missed first
            CHECK(e.sd == doctest::Approx(0.1));
        }
        CHECK(seen == 1);
    }
    // The best clears the line: it takes the key either way, d unset.
    {
        PairBeliefs sure;
        sure.Set(0, 1, 0.1);
        sure.Set(0, 2, 0.1);
        for (const bool testAll : { false, true }) {
            const auto in = HeldKeyTwo(-0.5, -0.7, &sure, testAll);
            const auto out = SA::Allocate(in);
            CHECK(in.candidates[out.slots[0].src].formID == 2);
            for (const auto& e : out.events) {
                if (e.kind == SA::EventKind::HoldGaveWay) CHECK(e.d == SA::kNone);
            }
        }
    }
    // Nobody clears it: the holder stays either way.
    {
        PairBeliefs wide;
        wide.Set(0, 1, 1.0);
        wide.Set(0, 2, 1.0);
        CHECK(ShownOn0(HeldKeyTwo(-0.5, -0.7, &wide, true)) == 1);
    }
    // The best one's pair has no belief: the fixed margin decided it
    // (0.3 < ln 1.5), and the fixed line is the same for every lower
    // challenger, so the hold stops there even with the switch on.
    {
        PairBeliefs noBest;
        noBest.Set(0, 2, 0.05);
        CHECK(ShownOn0(HeldKeyTwo(-0.7, -0.75, &noBest, true)) == 1);
    }
    // A second challenger that does not outscore the holder never takes it.
    {
        PairBeliefs b2;
        b2.Set(0, 1, 1.0);
        b2.Set(0, 2, 0.0);
        CHECK(ShownOn0(HeldKeyTwo(-0.5, -1.0, &b2, true)) == 1);
    }
}

TEST_CASE("bTestAllChallengers: the fixed-margin path is unchanged by the switch (no beliefs)")
{
    // The golden snapshots and the fallback ranking carry no beliefs: the
    // switch must not change one output there.
    T::SyntheticGenerator gen(4243, T::SyntheticSpec{ .exoticSettings = true });
    int diffs = 0;
    for (int s = 0; s < 300; ++s) {
        auto settings = gen.RandomSettings();
        const auto layout = gen.RandomLayout();
        settings.testAllChallengers = false;
        auto in = gen.Next(settings, layout, SA::PageMemory{}, true);
        const auto a = SA::Allocate(in);
        in.settings.testAllChallengers = true;
        const auto b = SA::Allocate(in);
        const auto d = T::DiffOutputs(in, a, b);
        diffs += d.empty() ? 0 : 1;
        CHECK(d.empty());
    }
    CHECK(diffs == 0);
}

TEST_CASE("bTestAllChallengers: no swap-back on fixed beliefs, and the pages settle (property test)")
{
    // The R9 property test's worlds with the switch on: unique keys, then
    // duplicate keys and names kept. Every accepted swap still clears a line
    // >= 0 that is symmetric in its pair, so no reversal; and the switch is
    // exercised (give-ways past a higher challenger happen).
    for (const bool uniqueKeys : { true, false }) {
        std::mt19937 rng(uniqueKeys ? 20261031u : 20261032u);
        T::SyntheticGenerator gen(uniqueKeys ? 79 : 80,
            T::SyntheticSpec{ .exoticSettings = true, .formPool = uniqueKeys ? 40 : 12, .maxCandidates = 30 });
        int worlds = 0, giveWays = 0, pastHigher = 0, swapBacks = 0, unsettled = 0;
        for (int s = 0; s < 600; ++s) {
            FixedWorld w = MakeWorld(rng, gen, uniqueKeys);
            w.in.settings.testAllChallengers = true;
            const auto policy = SA::LogScorePolicy::From(w.in.settings);
            std::set<std::pair<std::uint32_t, std::uint32_t>> beaten;
            SA::Input in = w.in;
            in.beliefs = &w.table;
            std::uniform_int_distribution<int> dt(0, 30);
            int late = 0;
            const int passes = 12;
            for (int p = 0; p < passes; ++p) {
                in.nowNs += static_cast<std::int64_t>(dt(rng)) * 100'000'000LL;
                const auto out = SA::Allocate(in, policy);
                for (const auto& e : out.events) {
                    if (e.kind != SA::EventKind::HoldGaveWay) continue;
                    ++giveWays;
                    if (e.d != SA::kNone) ++pastHigher;
                    if (p >= passes - 3) ++late;
                    if (beaten.contains({ e.b, e.c })) ++swapBacks;
                    beaten.insert({ e.c, e.b });
                }
                in.memory = out.memory;
                in.generationMatches = out.generationMatches;
            }
            INFO("world " << s << " unique " << uniqueKeys);
            CHECK(late == 0);
            unsettled += late > 0 ? 1 : 0;
            ++worlds;
        }
        MESSAGE("bTestAllChallengers on, " << std::string(uniqueKeys ? "unique keys" : "duplicate keys") << ": " << giveWays
                << " give-ways in " << worlds << " worlds (" << pastHigher << " past a higher challenger), "
                << swapBacks << " swap-backs, " << unsettled << " unsettled");
        CHECK(swapBacks == 0);
        CHECK(unsettled == 0);
        CHECK(giveWays > 100);
        CHECK(pastHigher > 0);
    }
}

TEST_CASE("effect repeat discount: no swap-back on fixed beliefs, and the pages settle (property test)")
{
    // 0.24.61: R9's worlds with the effect repeat discount on: every row in
    // one of a few clusters (or exempt), x0.25-0.75, one or two free. With
    // the scores fixed the cluster order settles on the first run, every
    // row's term with it, and the hold on fixed scores answers no swap with
    // a swap back: with nothing moving the page settles -- with the
    // challenger rule and with the fixed margin.
    for (const bool withBeliefs : { true, false }) {
        std::mt19937 rng(withBeliefs ? 20261206u : 20261207u);
        T::SyntheticGenerator gen(withBeliefs ? 81 : 82,
            T::SyntheticSpec{ .exoticSettings = true, .formPool = 40, .maxCandidates = 30 });
        int worlds = 0, giveWays = 0, byEffect = 0, swapBacks = 0, unsettled = 0;
        for (int s = 0; s < 600; ++s) {
            FixedWorld w = MakeWorld(rng, gen);
            std::uniform_int_distribution<int> cluster(0, 3);   // 0 = exempt
            for (auto& c : w.in.candidates) c.effectKey = static_cast<std::uint32_t>(cluster(rng));
            w.in.settings.effectRepeat = true;
            const float discounts[] = { 0.25f, 0.5f, 0.75f };
            w.in.settings.effectDiscount = discounts[s % 3];
            w.in.settings.effectFree = (s % 2) + 1u;
            const auto policy = SA::LogScorePolicy::From(w.in.settings);
            std::set<std::pair<std::uint32_t, std::uint32_t>> beaten;
            SA::Input in = w.in;
            in.beliefs = withBeliefs ? &w.table : nullptr;
            std::uniform_int_distribution<int> dt(0, 30);
            int late = 0;
            const int passes = 12;
            std::vector<std::vector<SA::PageSlot>> pages;
            for (int p = 0; p < passes; ++p) {
                in.nowNs += static_cast<std::int64_t>(dt(rng)) * 100'000'000LL;
                const auto out = SA::Allocate(in, policy);
                for (const auto& e : out.events) {
                    if (e.kind != SA::EventKind::HoldGaveWay) continue;
                    ++giveWays;
                    if (e.byEffect) ++byEffect;
                    if (p >= passes - 3) ++late;
                    if (beaten.contains({ e.b, e.c })) ++swapBacks;
                    beaten.insert({ e.c, e.b });
                }
                pages.push_back(SA::PageOf(in, out));
                in.memory = out.memory;
                in.generationMatches = out.generationMatches;
            }
            INFO("world " << s << " beliefs " << withBeliefs);
            CHECK(late == 0);
            // The page itself settles, not only the hold: the last four
            // passes show the same items on the same keys (a page cycling
            // through the fill, the seating or a rehome with no give-way
            // would pass the event count).
            const bool still = pages[passes - 1] == pages[passes - 4] && pages[passes - 2] == pages[passes - 4] &&
                               pages[passes - 3] == pages[passes - 4];
            CHECK(still);
            unsettled += (late > 0 || !still) ? 1 : 0;
            ++worlds;
        }
        MESSAGE("effect repeat on, " << std::string(withBeliefs ? "challenger rule" : "fixed margin") << ": "
                << giveWays << " give-ways in " << worlds << " worlds (" << byEffect << " decided by the discount), "
                << swapBacks << " swap-backs, " << unsettled << " unsettled");
        CHECK(swapBacks == 0);
        CHECK(unsettled == 0);
        CHECK(giveWays > 100);
        CHECK(byEffect > 0);
    }
}

TEST_CASE("effect repeat discount: under moving scores and items coming and going, the page is the plain hold's on the run's scores, and a lead changes only past the margin (property test)")
{
    // 0.24.61, the second adversarial review: scores move every pass (a
    // random walk), and items come and go -- a candidate leaves the list and
    // comes back (used up, filtered), is equipped (refused by the keys that
    // skip equipped items), is shown by a pinned override of its own form
    // ([Overrides] bPin*ToSlot) or a pinned override of another takes the
    // first key, a cached wildcard sits on the seat. Every Regular, the class
    // cap off.
    //
    // Two checks, every pass, nothing skipped:
    //   1. The page with the discount is the page the PLAIN hold (discount
    //      off) builds on the scores raw + term, each row's term the run's
    //      (Output::effectRank), and the plain hold carrying its own memory:
    //      the same items on the same keys, the same seats. So the discount
    //      makes no key change the plain hold would not make on the scores
    //      it weighs: no change inside a run comes from the discount (the
    //      review's cascade, a holder discounted for a twin that gave way
    //      later), only the scores it hands the hold.
    //   2. Those terms are the rule's: every row's place in its cluster
    //      equals the place a plain reference (ReferenceRanks above) gives it
    //      from the raw scores and its own history -- the absence window,
    //      rows leaving and coming back, the seats an emptied order starts
    //      from, the tiers against the best row below -- every pass, every
    //      cluster, nothing skipped; and the leaders trail no row of their
    //      cluster by more than the lead's margin.
    for (const bool withBeliefs : { true, false }) {
        std::mt19937 rng(withBeliefs ? 20261210u : 20261211u);
        T::SyntheticGenerator gen(withBeliefs ? 85 : 86,
            T::SyntheticSpec{ .exoticSettings = true, .formPool = 40, .maxCandidates = 30 });
        std::uniform_real_distribution<double> u(0.0, 1.0);
        int worlds = 0, passesRun = 0, giveWays = 0, byEffect = 0, pageMismatches = 0, seatMismatches = 0;
        int leadChecks = 0, leadSwaps = 0, leadViolations = 0, comings = 0, overrideRuns = 0, wildcardRuns = 0;
        int rankMismatches = 0;
        for (int s = 0; s < 300; ++s) {
            FixedWorld w = MakeWorld(rng, gen);
            auto& set = w.in.settings;
            set.effectRepeat = true;
            const float discounts[] = { 0.25f, 0.5f, 0.75f };
            set.effectDiscount = discounts[s % 3];
            set.effectFree = (s % 2) + 1u;
            const float homes[] = { 0.0f, 5.0f, 20.0f, 60.0f };   // the absence window: 10 s (the floor), 20 s, 60 s
            set.homeKeyMemorySec = homes[(s / 2) % 4];
            set.classDiscount = 1.0f;   // the class cap off: one term to reason about
            set.challengerMargin = static_cast<float>(0.5 * u(rng));
            set.fillJobKeysFromRegular = false;
            set.keepSlotPositions = true;
            set.holdSeatedItems = true;
            for (auto& sl : w.in.slots) {
                sl.classIndex = T::kRegular;
                sl.regular = true;
                sl.skipEquipped = u(rng) < 0.5;
                sl.wildcardsEnabled = u(rng) < 0.7;
                sl.remembrance = false;
                sl.overrideAccept = 0;
            }
            w.in.slots[0].overrideAccept = 1u << 0;
            std::uniform_int_distribution<int> cluster(0, 3);   // 0 = exempt
            for (auto& c : w.in.candidates) {
                c.effectKey = static_cast<std::uint32_t>(cluster(rng));
                c.matchMask = 1u << T::kRegular;
                c.isEquipped = false;
                c.playerEquipped = false;
                c.isRememberedOnly = false;
            }
            const auto policy = SA::LogScorePolicy::From(set);
            auto plainSet = set;
            plainSet.effectRepeat = false;
            const auto plainPolicy = SA::LogScorePolicy::From(plainSet);

            std::vector<SA::CandidateRec> all = w.in.candidates;   // every row the world has, present or not
            std::vector<bool> present(all.size(), true);
            std::uint32_t pinnedForm = 0;                         // the cached wildcard's form, 0 = none
            int overrideKind = 0;                                 // 0 none, 1 another form, 2 a candidate's own form
            std::uint32_t overrideForm = 0;
            SA::PageMemory mem1 = w.in.memory;
            SA::PageMemory mem2 = w.in.memory;
            bool gen1 = true, gen2 = true;
            std::int64_t now = w.in.nowNs;
            std::vector<RefPlace> refOrder;   // the reference's own history
            std::map<std::uint64_t, std::uint32_t> prevRank;

            std::normal_distribution<double> step(0.0, 0.12);
            const int passes = 40;
            for (int p = 0; p < passes; ++p) {
                now += u(rng) < 0.05 ? 12'000'000'000LL : 300'000'000LL;   // now and then past the absence window
                for (auto& c : all) c.score += step(rng);
                // Items coming and going.
                if (u(rng) < 0.15) {
                    const auto k = static_cast<std::size_t>(gen.Int(0, static_cast<int>(all.size()) - 1));
                    present[k] = !present[k];
                    ++comings;
                }
                if (u(rng) < 0.15) {
                    auto& c = all[static_cast<std::size_t>(gen.Int(0, static_cast<int>(all.size()) - 1))];
                    c.isEquipped = !c.isEquipped;
                }
                if (u(rng) < 0.12) {
                    overrideKind = gen.Int(0, 2);
                    overrideForm = all[static_cast<std::size_t>(gen.Int(0, static_cast<int>(all.size()) - 1))].formID;
                }
                if (u(rng) < 0.12) {
                    pinnedForm = u(rng) < 0.5
                        ? 0u
                        : all[static_cast<std::size_t>(gen.Int(0, static_cast<int>(all.size()) - 1))].formID;
                }

                SA::Input in = w.in;
                in.nowNs = now;
                in.beliefs = withBeliefs ? &w.table : nullptr;
                in.candidates.clear();
                for (std::size_t k = 0; k < all.size(); ++k) {
                    if (present[k]) in.candidates.push_back(all[k]);
                }
                std::stable_sort(in.candidates.begin(), in.candidates.end(),
                    [](const SA::CandidateRec& a, const SA::CandidateRec& b) { return a.score > b.score; });
                in.overridesActive = overrideKind != 0;
                in.overrides.clear();
                if (overrideKind != 0) {
                    SA::OverrideRec o;
                    o.formID = overrideKind == 1 ? 0xF00u : overrideForm;
                    o.dedupKey = o.formID;
                    o.name = overrideKind == 1 ? std::string("Urgent") : std::string();
                    if (overrideKind == 2) {
                        for (const auto& c : all) {
                            if (c.formID == overrideForm) {
                                o.dedupKey = c.dedupKey;
                                o.uniqueID = c.uniqueID;
                                o.name = c.name;
                            }
                        }
                    }
                    o.category = 0;
                    o.pinnedToSlot = true;
                    o.matchMask = 1u << T::kRegular;
                    in.overrides.push_back(o);
                    ++overrideRuns;
                }
                in.wildcard = {};
                in.wildcard.roll = false;
                for (std::uint32_t i = 0; i < in.candidates.size(); ++i) {
                    if (pinnedForm != 0 && in.candidates[i].formID == pinnedForm) in.wildcard.pinned = i;
                }
                wildcardRuns += in.wildcard.pinned != SA::kNone ? 1 : 0;

                SA::Input in1 = in;
                in1.memory = mem1;
                in1.generationMatches = gen1;
                const auto out1 = SA::Allocate(in1, policy);
                REQUIRE(out1.effectRank.size() == in1.candidates.size());

                // The plain hold on the run's scores.
                SA::Input in2 = in;
                in2.settings = plainSet;
                in2.memory = mem2;
                in2.generationMatches = gen2;
                for (std::size_t i = 0; i < in2.candidates.size(); ++i) {
                    const std::uint32_t r = out1.effectRank[i];
                    if (r != SA::kNone) in2.candidates[i].score += Huginn::Core::EffectRepeat::Term(set.effectDiscount, set.effectFree, r);
                }
                std::vector<std::uint32_t> perm(in2.candidates.size());
                for (std::uint32_t i = 0; i < perm.size(); ++i) perm[i] = i;
                std::stable_sort(perm.begin(), perm.end(), [&](std::uint32_t a, std::uint32_t b) {
                    return in2.candidates[a].score > in2.candidates[b].score;
                });
                std::vector<SA::CandidateRec> sorted;
                std::uint32_t pinned2 = SA::kNone;
                for (std::uint32_t k = 0; k < perm.size(); ++k) {
                    if (perm[k] == in.wildcard.pinned) pinned2 = k;
                    sorted.push_back(in2.candidates[perm[k]]);
                }
                in2.candidates = std::move(sorted);
                in2.wildcard.pinned = pinned2;
                const auto out2 = SA::Allocate(in2, plainPolicy);

                const bool samePage = SA::PageOf(in1, out1) == SA::PageOf(in2, out2);
                const bool sameSeats = out1.memory.seats == out2.memory.seats &&
                                       out1.memory.lastPlaced == out2.memory.lastPlaced &&
                                       out1.memory.homeClaims == out2.memory.homeClaims &&
                                       out1.memory.departed == out2.memory.departed;
                INFO("world " << s << " beliefs " << withBeliefs << " pass " << p);
                CHECK(samePage);
                CHECK(sameSeats);
                pageMismatches += samePage ? 0 : 1;
                seatMismatches += sameSeats ? 0 : 1;
                for (const auto& e : out1.events) {
                    if (e.kind != SA::EventKind::HoldGaveWay) continue;
                    ++giveWays;
                    byEffect += e.byEffect ? 1 : 0;
                }

                // The terms are the rule's: the reference, from the raw
                // scores and its own history.
                const auto expected = ReferenceRanks(in1, policy, refOrder);
                const bool sameRanks = expected == out1.effectRank;
                CHECK(sameRanks);
                rankMismatches += sameRanks ? 0 : 1;
                // ...and the leaders trail no row of their cluster by more
                // than the lead's margin.
                std::map<std::uint32_t, double> weakestLeader, bestOther;
                for (std::size_t i = 0; i < in1.candidates.size(); ++i) {
                    const std::uint32_t r = out1.effectRank[i];
                    if (r == SA::kNone) continue;
                    const std::uint32_t k = in1.candidates[i].effectKey;
                    const double sc = in1.candidates[i].score;
                    if (r < set.effectFree) {
                        weakestLeader[k] = weakestLeader.contains(k) ? std::min(weakestLeader[k], sc) : sc;
                    } else {
                        bestOther[k] = bestOther.contains(k) ? std::max(bestOther[k], sc) : sc;
                    }
                }
                for (const auto& [k, b] : bestOther) {
                    ++leadChecks;
                    const bool ok = !policy.LeadExceeds(b, weakestLeader[k]);
                    CHECK(ok);
                    leadViolations += ok ? 0 : 1;
                }
                for (std::size_t i = 0; i < in1.candidates.size(); ++i) {
                    if (out1.effectRank[i] == 0 && prevRank.contains(in1.candidates[i].dedupKey) &&
                        prevRank[in1.candidates[i].dedupKey] != 0) {
                        ++leadSwaps;
                    }
                }
                prevRank.clear();
                for (std::size_t i = 0; i < in1.candidates.size(); ++i) {
                    if (out1.effectRank[i] != SA::kNone) prevRank[in1.candidates[i].dedupKey] = out1.effectRank[i];
                }

                mem1 = out1.memory;
                gen1 = out1.generationMatches;
                mem2 = out2.memory;
                gen2 = out2.generationMatches;
                ++passesRun;
            }
            ++worlds;
        }
        MESSAGE("effect repeat, moving scores and items coming and going, "
                << std::string(withBeliefs ? "challenger rule" : "fixed margin") << ": " << worlds << " worlds, "
                << passesRun << " passes, " << giveWays << " give-ways (" << byEffect << " decided by the discount), "
                << comings << " items leaving or coming back, " << overrideRuns << " runs under a pinned override, "
                << wildcardRuns << " with a wildcard on its seat; " << pageMismatches << " pages and " << seatMismatches
                << " seatings unlike the plain hold's; " << rankMismatches << " passes with a term unlike the "
                << "reference's; " << leadSwaps << " new leaders; " << leadViolations << " of " << leadChecks
                << " clusters with a row past its leader by more than the margin");
        CHECK(pageMismatches == 0);
        CHECK(seatMismatches == 0);
        CHECK(leadViolations == 0);
        CHECK(rankMismatches == 0);
        CHECK(byEffect > 20);
        CHECK(leadSwaps > 20);
        CHECK(overrideRuns > 100);
        CHECK(wildcardRuns > 100);
    }
}
