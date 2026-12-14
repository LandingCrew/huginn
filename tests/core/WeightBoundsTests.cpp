// The weight bounds (core/WeightBounds.h): tools/fit/bounds.csv, generated
// into core/WeightBoundRules.h by tools/fit/make_weight_bounds.py and held by
// the online update (core/ChoiceUpdate.h) and the load (Clamp).
//
//   - the header is the csv, rule for rule (this test reads the csv);
//   - the globs match as fnmatchcase does, and the table's masks give every
//     weight the intersection of its rules;
//   - the load clamp on the bootstrap shipped until 0.24.64 (R6's fit, made
//     before the bounds; frozen in tests/core/fixtures/bootstrap/): the
//     counts, nothing outside after it, a pinned weight's variance the
//     prior's and every other variance untouched, the recent rows untouched,
//     idempotent; the shipped one (0.24.65, fit under the bounds) needs none;
//   - the update never moves a pinned weight (mean or variance) and never
//     leaves a bounded mean below its bound, over random update sequences
//     (theta, strength), and leaves the recent rows free (2026-12-07);
//   - the sd of a fortify potion at a fight's start before and after the
//     pinned variances' reset;
//   - without a table the update is the code before the bounds: the engine
//     B pinned rows (tests/core/EngineBPinTests.cpp) update the same with the
//     bounds on, and the models differ only by the load clamp.

#include "DumpCsv.h"
#include "core/Bootstrap.h"
#include "core/ChoiceScore.h"
#include "core/ChoiceUpdate.h"
#include "core/WeightBoundRules.h"
#include "core/WeightBounds.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace Huginn::Core;
namespace C = Huginn::Core::Choice;
namespace WB = Huginn::Core::WeightBounds;

namespace
{
    std::string ReadFile(const std::string& rel)
    {
        std::ifstream in(std::string(HUGINN_REPO_ROOT) + "/" + rel, std::ios::binary);
        REQUIRE_MESSAGE(in.good(), "cannot open " << rel);
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    /// The bootstrap shipped until 0.24.64 (R6's fit, made before the bounds).
    constexpr const char* kFile0_24_64 = "tests/core/fixtures/bootstrap/Huginn_Bootstrap_0.24.64.json";

    C::Model ShippedRaw()
    {
        const auto r = Bootstrap::Read(ReadFile(kFile0_24_64));
        REQUIRE(r.Ok());
        return Bootstrap::MapToBuild(*r.doc).model;
    }

    std::size_t Col(Effect::Col c) { return static_cast<std::size_t>(c); }
    std::size_t Need(Needs::NeedId k) { return static_cast<std::size_t>(k); }

    std::uint64_t Bits(double d)
    {
        std::uint64_t u = 0;
        std::memcpy(&u, &d, sizeof u);
        return u;
    }

    /// Every weight of two models, bit for bit.
    void SameModel(const C::Model& a, const C::Model& b)
    {
        REQUIRE(a.theta.size() == b.theta.size());
        REQUIRE(a.strength.size() == b.strength.size());
        REQUIRE(a.recent.size() == b.recent.size());
        std::size_t diff = 0;
        for (std::size_t i = 0; i < a.theta.size(); ++i) {
            diff += Bits(a.theta[i].mu) != Bits(b.theta[i].mu) || Bits(a.theta[i].var) != Bits(b.theta[i].var);
        }
        for (std::size_t i = 0; i < a.strength.size(); ++i) {
            diff += Bits(a.strength[i].mu) != Bits(b.strength[i].mu) || Bits(a.strength[i].var) != Bits(b.strength[i].var);
        }
        for (std::size_t f = 0; f < a.recent.size(); ++f) {
            for (std::size_t j = 0; j < a.recent[f].theta.size(); ++j) {
                diff += Bits(a.recent[f].theta[j].mu) != Bits(b.recent[f].theta[j].mu) ||
                        Bits(a.recent[f].theta[j].var) != Bits(b.recent[f].theta[j].var);
            }
        }
        diff += Bits(a.covered.mu) != Bits(b.covered.mu) || Bits(a.covered.var) != Bits(b.covered.var);
        CHECK(diff == 0);
    }

    /// The bound of (row, column) straight from the rules, no masks.
    WB::Bound Direct(std::string_view row, std::string_view col)
    {
        WB::Bound b;
        for (const auto& r : WB::kRules) {
            if (!WB::GlobMatch(r.need, row) || !WB::GlobMatch(r.column, col)) continue;
            b.lo = std::max(b.lo, r.lower);
            b.hi = std::min(b.hi, r.upper);
        }
        return b;
    }
}

TEST_CASE("weight bounds: WeightBoundRules.h is tools/fit/bounds.csv, rule for rule")
{
    std::ifstream in(std::string(HUGINN_REPO_ROOT) + "/tools/fit/bounds.csv", std::ios::binary);
    REQUIRE(in.good());
    std::string line;
    REQUIRE(std::getline(in, line));
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const auto header = Huginn::Test::SplitCsv(line);
    std::map<std::string, std::size_t> col;
    for (std::size_t i = 0; i < header.size(); ++i) col[header[i]] = i;
    for (const char* name : { "need", "column", "lower", "upper", "why" }) {
        REQUIRE_MESSAGE(col.contains(name), "bounds.csv has no column " << name);
    }
    auto num = [](const std::string& s, double none) { return s.empty() ? none : std::stod(s); };
    std::size_t i = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        const auto f = Huginn::Test::SplitCsv(line);
        REQUIRE(f.size() == header.size());
        if (f[col["need"]].empty() || f[col["need"]][0] == '#') continue;
        REQUIRE(i < WB::kRules.size());
        INFO("rule " << i << ": " << f[col["need"]] << " x " << f[col["column"]]);
        CHECK(WB::kRules[i].need == f[col["need"]]);
        CHECK(WB::kRules[i].column == f[col["column"]]);
        CHECK(WB::kRules[i].lower == num(f[col["lower"]], -WB::kNoBound));
        CHECK(WB::kRules[i].upper == num(f[col["upper"]], WB::kNoBound));
        ++i;
    }
    CHECK(i == WB::kRules.size());
}

TEST_CASE("weight bounds: the glob is fnmatchcase's * and ?")
{
    CHECK(WB::GlobMatch("*", ""));
    CHECK(WB::GlobMatch("*", "in_combat"));
    CHECK(WB::GlobMatch("*", "(bias)"));
    CHECK(WB::GlobMatch("fortify_skill", "fortify_skill"));
    CHECK_FALSE(WB::GlobMatch("fortify_skill", "fortify_skill_destruction"));
    CHECK(WB::GlobMatch("fortify_skill_*", "fortify_skill_destruction"));
    CHECK_FALSE(WB::GlobMatch("fortify_skill_*", "fortify_skill"));
    CHECK(WB::GlobMatch("fortify_skill_*", "fortify_skill_"));
    CHECK(WB::GlobMatch("regen_*", "regen_health"));
    CHECK_FALSE(WB::GlobMatch("regen_*", "weaken_regen_health"));   // anchored
    CHECK_FALSE(WB::GlobMatch("regen_*", "regen"));
    CHECK(WB::GlobMatch("recent_*", "recent_kind_potion"));
    CHECK(WB::GlobMatch("re?en", "regen"));
    CHECK_FALSE(WB::GlobMatch("re?en", "reen"));
    CHECK(WB::GlobMatch("*_health", "regen_health"));
    CHECK(WB::GlobMatch("a*b*c", "aXXbYYc"));
    CHECK_FALSE(WB::GlobMatch("a*b*c", "aXXbYY"));
    CHECK(WB::GlobMatch("**x", "x"));
    CHECK_FALSE(WB::GlobMatch("Fortify_skill", "fortify_skill"));   // case-sensitive
}

TEST_CASE("weight bounds: the shipped table (the buff-pairs design, 2026-12-06)")
{
    const auto& t = WB::Shipped();
    CHECK(t.RuleCount() == WB::kRules.size());
    const std::size_t combat = Need(Needs::NeedId::in_combat);
    for (const auto fam : { Effect::Col::fortify_skill, Effect::Col::fortify_combat, Effect::Col::fortify_vital }) {
        for (std::size_t k = 0; k < C::K; ++k) {
            const auto b = t.Theta(k, Col(fam));
            CHECK(b.Fixed());
            CHECK(b.lo == 0.0);
        }
        CHECK(t.Bias(Col(fam)).Fixed());
    }
    for (const auto c : { Effect::Col::regen, Effect::Col::fortify_skill_destruction, Effect::Col::fortify_combat_crit,
                          Effect::Col::fortify_vital_health, Effect::Col::regen_magicka, Effect::Col::skill_matches_hand }) {
        const auto b = t.Theta(combat, Col(c));
        CHECK_FALSE(b.Fixed());
        CHECK(b.lo == 0.0);
        CHECK(b.hi == WB::kNoBound);
    }
    for (const auto c : { Effect::Col::restore_health, Effect::Col::resist_fire, Effect::Col::damage,
                          Effect::Col::weaken_regen_health, Effect::Col::kind_potion }) {
        CHECK(t.Theta(combat, Col(c)).Free());
    }

    // The masks against the rules applied directly, on every row and column;
    // and no two rules contradict anywhere (fitlib.theta_bounds refuses that).
    std::size_t pinned = 0, lower = 0;
    for (std::size_t j = 0; j < C::J; ++j) {
        const std::string_view col = Effect::kColumns[j].id;
        for (std::size_t k = 0; k < C::K; ++k) {
            const auto a = t.Theta(k, j);
            const auto d = Direct(Needs::kNeeds[k].id, col);
            REQUIRE(a.lo == d.lo);
            REQUIRE(a.hi == d.hi);
            REQUIRE(a.lo <= a.hi);
            pinned += a.Fixed() ? 1 : 0;
            lower += !a.Fixed() && a.lo > -WB::kNoBound ? 1 : 0;
        }
        const auto a = t.Bias(j);
        const auto d = Direct("(bias)", col);
        REQUIRE(a.lo == d.lo);
        REQUIRE(a.hi == d.hi);
    }
    // 3 family columns pinned under every need; 34 buff columns bounded below
    // (regen, 3 + 18 + 8 + 3 specifics, skill_matches_hand).
    CHECK(pinned == 3 * C::K);
    CHECK(lower == 34 * C::K);
}

TEST_CASE("weight bounds: the load clamp on the 0.24.64 bootstrap")
{
    const C::Model raw = ShippedRaw();
    C::Model m = raw;
    const auto& t = WB::Shipped();
    const auto before = WB::Count(m, t);
    const auto rep = WB::Clamp(m, t);
    MESSAGE("0.24.64 bootstrap: " << rep.Total() << " means clamped (" << rep.pinned << " pinned, " << rep.lower
                                  << " raised, " << rep.upper << " lowered; theta " << rep.theta << ", bias "
                                  << rep.bias << "), largest " << rep.largest << "; " << rep.pinnedVar
                                  << " pinned variances set to " << WB::kPinnedVar << " (largest " << rep.pinnedVarMax
                                  << ")");
    // The 2026-12-06 bootstrap (cd246919's fit with 0.24.31's re-seed): every
    // family weight it carries is non-zero but 47 of the 282 under the file's
    // needs, and 1164 theta buff weights are below 0 (tools/fit's own count
    // against the same csv agrees). Its recent rows (156 family weights off
    // 0, 913 buff weights below it) are no longer bounded (2026-12-07): until
    // then the clamp moved 2468 means, theta 1399 and recent 1069.
    CHECK(rep.theta == 235 + 1164);
    CHECK(rep.pinned == 235);
    CHECK(rep.lower == 1164);
    CHECK(rep.Total() == 1399);
    CHECK(rep.upper == 0);
    CHECK(rep.strength == 0);   // graded: no strength block
    CHECK(rep.bias == 0);       // no theta_bias
    CHECK(rep.largest == doctest::Approx(1.1191).epsilon(1e-3));   // combat_onset x fortify_vital
    CHECK(before.outside == rep.Total());
    // Every pinned weight under the needs the file has carried the file's
    // variance (precision 11.1111 rounded at best, 0.83 - 0.98 where the fit
    // lifted a family): all reset; the needs the file lacks hold the prior's
    // exactly already.
    CHECK(rep.pinnedVar == 3 * (C::K - 3));   // BootstrapTests: needsPrior == 3
    CHECK(rep.pinnedVarMax > 0.85);
    CHECK(rep.Changed());

    const auto after = WB::Count(m, t);
    CHECK(after.outside == 0);
    CHECK(after.pinned == before.pinned);
    CHECK(after.bounded == before.bounded);
    CHECK(after.atBound >= rep.lower);

    // Only means move, only the bounded ones, only onto their bound; only a
    // pinned weight's variance changes, to the prior's.
    std::size_t varChanged = 0;
    for (std::size_t k = 0; k < C::K; ++k) {
        for (std::size_t j = 0; j < C::J; ++j) {
            const auto& a = raw.Th(k, j);
            const auto& b = m.Th(k, j);
            const auto bd = t.Theta(k, j);
            if (bd.Fixed()) {
                CHECK(Bits(b.var) == Bits(WB::kPinnedVar));
                varChanged += Bits(a.var) != Bits(b.var) ? 1u : 0u;
            }
            else {
                CHECK(Bits(a.var) == Bits(b.var));
            }
            if (a.mu == b.mu) continue;
            REQUIRE_FALSE(bd.Free());
            CHECK(b.mu == bd.Project(a.mu));
        }
    }
    CHECK(varChanged == rep.pinnedVar);
    // The prior: the dense one Bootstrap gives a weight the file lacks, the
    // fit's sig_dense squared.
    CHECK(Bits(WB::kPinnedVar) == Bits(1.0 / Bootstrap::kPrecisionDense));
    CHECK(WB::kPinnedVar == doctest::Approx(0.09).epsilon(1e-12));
    // The recent rows: untouched, mean and variance, their negative buff
    // weights included.
    REQUIRE(m.recent.size() == raw.recent.size());
    std::size_t recentNegBuff = 0, recentFamOff = 0;
    for (std::size_t f = 0; f < m.recent.size(); ++f) {
        for (std::size_t j = 0; j < m.recent[f].theta.size(); ++j) {
            CHECK(Bits(m.recent[f].theta[j].mu) == Bits(raw.recent[f].theta[j].mu));
            CHECK(Bits(m.recent[f].theta[j].var) == Bits(raw.recent[f].theta[j].var));
            const auto bd = t.Theta(0, j);   // the column's bound under a theta row (the '*' rules)
            if (bd.Fixed()) recentFamOff += m.recent[f].theta[j].mu != 0.0 ? 1u : 0u;
            else if (!bd.Free() && m.recent[f].theta[j].mu < 0.0) ++recentNegBuff;
        }
    }
    MESSAGE("recent rows kept as the file has them: " << recentFamOff << " family weights off 0, " << recentNegBuff
                                                       << " buff weights below 0");
    CHECK(recentFamOff == 156);
    CHECK(recentNegBuff == 913);
    CHECK(m.Th(Need(Needs::NeedId::combat_onset), Col(Effect::Col::fortify_vital)).mu == 0.0);
    CHECK(m.Th(Need(Needs::NeedId::in_combat), Col(Effect::Col::fortify_combat)).mu == 0.0);

    // Once is enough.
    const C::Model once = m;
    CHECK_FALSE(WB::Clamp(m, t).Changed());
    SameModel(once, m);
}

TEST_CASE("weight bounds: the shipped bootstrap (the 2026-12-11 fit, under the same table) needs no clamp")
{
    // 0.24.65 ships a fit made under tools/fit/bounds.csv (its source.bounds
    // block): no mean outside its bounds, so the load clamp moves none. The
    // pinned weights carry the fit's prior precision as the file writes it
    // (11.1111, six digits), so their variances are set to kPinnedVar's exact
    // bits, a move of under 1e-6.
    const auto r = Bootstrap::Read(ReadFile("configs/Huginn_Bootstrap.json"));
    REQUIRE(r.Ok());
    C::Model m = Bootstrap::MapToBuild(*r.doc).model;
    const auto& t = WB::Shipped();
    const auto before = WB::Count(m, t);
    MESSAGE("shipped bootstrap: " << before.pinned << " pinned, " << before.bounded << " bounded, "
                                  << before.atBound << " at a bound, " << before.outside << " outside");
    CHECK(before.outside == 0);
    CHECK(before.pinned == 3 * C::K);   // the three family columns under every need
    const auto rep = WB::Clamp(m, t);
    CHECK(rep.Total() == 0);
    CHECK(rep.pinnedVar <= 3 * C::K);
    if (rep.pinnedVar > 0) CHECK(rep.pinnedVarMax == doctest::Approx(WB::kPinnedVar).epsilon(1e-5));
    for (const auto k : { Needs::NeedId::combat_onset, Needs::NeedId::in_combat, Needs::NeedId::boss_fight }) {
        CHECK(m.Th(Need(k), Col(Effect::Col::fortify_skill)).mu == 0.0);
        CHECK(m.Th(Need(k), Col(Effect::Col::fortify_combat)).mu == 0.0);
        CHECK(m.Th(Need(k), Col(Effect::Col::fortify_vital)).mu == 0.0);
    }
}

TEST_CASE("weight bounds: a saved weight outside them (a THTA from before the bounds) is clamped")
{
    C::Model m = ShippedRaw();
    const auto& t = WB::Shipped();
    WB::Clamp(m, t);
    // As ImportEntries applies a save: the learned values, then the clamp.
    const std::size_t k = Need(Needs::NeedId::in_combat);
    m.Th(k, Col(Effect::Col::fortify_skill)) = C::Weight{ -0.53, 0.05 };
    m.Th(k, Col(Effect::Col::fortify_combat_attack_damage)) = C::Weight{ -0.64, 0.04 };
    m.Th(k, Col(Effect::Col::resist_fire)) = C::Weight{ -0.7, 0.04 };   // free
    REQUIRE_FALSE(m.recent.empty());
    m.recent[0].theta[Col(Effect::Col::regen)] = C::Weight{ -0.2, 0.06 };   // a recent row: free
    m.recent[0].theta[Col(Effect::Col::fortify_skill)] = C::Weight{ 0.4, 0.07 };
    const auto rep = WB::Clamp(m, t);
    CHECK(rep.pinned == 1);
    CHECK(rep.lower == 1);
    CHECK(rep.pinnedVar == 1);   // the saved pinned weight; the rest kept the prior's from the first clamp
    CHECK(rep.pinnedVarMax == 0.05);
    CHECK(m.Th(k, Col(Effect::Col::fortify_skill)).mu == 0.0);
    CHECK(m.Th(k, Col(Effect::Col::fortify_skill)).var == WB::kPinnedVar);   // the prior's, not the saved one
    CHECK(m.Th(k, Col(Effect::Col::fortify_combat_attack_damage)).mu == 0.0);
    CHECK(m.Th(k, Col(Effect::Col::fortify_combat_attack_damage)).var == 0.04);   // bounded, not pinned: as saved
    CHECK(m.Th(k, Col(Effect::Col::resist_fire)).mu == -0.7);
    CHECK(m.recent[0].theta[Col(Effect::Col::regen)].mu == -0.2);
    CHECK(m.recent[0].theta[Col(Effect::Col::fortify_skill)].mu == 0.4);
    CHECK(m.recent[0].theta[Col(Effect::Col::fortify_skill)].var == 0.07);
}

namespace
{
    /// A random choice set over bounded and free columns.
    std::vector<C::Member> RandomSet(std::mt19937_64& rng, C::Grading g)
    {
        using E = Effect::Col;
        static constexpr std::array<E, 14> cols{
            E::fortify_skill, E::fortify_skill_destruction, E::fortify_skill_one_handed, E::fortify_combat,
            E::fortify_combat_attack_damage, E::fortify_vital, E::fortify_vital_health, E::regen, E::regen_stamina,
            E::restore_health, E::resist_fire, E::damage, E::kind_potion, E::weaken_regen_health,
        };
        std::uniform_int_distribution<std::size_t> nRows(2, 7), nCols(1, 4), pick(0, cols.size() - 1);
        std::uniform_real_distribution<double> val(0.05, 1.0), unit(0.0, 1.0);
        std::vector<C::Member> set(nRows(rng));
        for (std::size_t i = 0; i < set.size(); ++i) {
            std::vector<C::SparseCol> cap;
            const std::size_t nc = nCols(rng);
            for (std::size_t c = 0; c < nc; ++c) cap.emplace_back(static_cast<std::uint16_t>(cols[pick(rng)]), val(rng));
            std::vector<C::SparseCol> cross;
            if (unit(rng) < 0.3) cross.emplace_back(static_cast<std::uint16_t>(E::skill_matches_hand), 1.0);
            set[i].attr = C::MakeAttr(g, cap, cross);
            set[i].form = 0x100u + static_cast<std::uint32_t>(i);
            set[i].offPage = unit(rng) < 0.2;
        }
        return set;
    }

    struct Sweep
    {
        std::size_t updates = 0, moved = 0, atLower = 0, recentMoved = 0, recentBelow = 0;
    };

    /// n_updates random updates under the bounds; after each, every pinned
    /// weight is exactly as it started and every bounded mean within bounds.
    Sweep RunProperty(C::Model m, std::uint64_t seed, std::size_t updates, bool punishBuffs)
    {
        const auto& t = WB::Shipped();
        WB::Clamp(m, t);
        const C::Model start = m;
        std::mt19937_64 rng(seed);
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        static constexpr std::array<Needs::NeedId, 6> needs{
            Needs::NeedId::in_combat, Needs::NeedId::combat_onset, Needs::NeedId::boss_fight,
            Needs::NeedId::health_deficit, Needs::NeedId::loadout_staff, Needs::NeedId::magicka_burn,
        };
        Sweep sw;
        for (std::size_t u = 0; u < updates; ++u) {
            std::array<double, C::K> n{};
            for (const auto k : needs) {
                if (unit(rng) < 0.6) n[Need(k)] = 0.2 + 0.8 * unit(rng);
            }
            std::vector<double> r(m.recent.size(), 0.0);
            for (double& v : r) {
                if (unit(rng) < 0.15) v = unit(rng);
            }
            const auto tick = C::MakeTick(m, n, r);
            const auto set = RandomSet(rng, m.grading);
            std::size_t chosen = static_cast<std::size_t>(unit(rng) * static_cast<double>(set.size())) % set.size();
            if (punishBuffs) {
                // the strongest evidence for "minus": always the row with the
                // fewest buff columns
                std::size_t best = 0, fewest = SIZE_MAX;
                for (std::size_t i = 0; i < set.size(); ++i) {
                    std::size_t buffs = 0;
                    for (const auto& [j, a] : set[i].attr.a) buffs += t.Column(j) ? 1 : 0;
                    if (buffs < fewest) {
                        fewest = buffs;
                        best = i;
                    }
                }
                chosen = best;
            }
            const auto res = C::Update(m, tick, set, chosen, &t);
            ++sw.updates;
            sw.moved += res.weightsMoved;
            if (unit(rng) < 0.3) C::GrowNeed(m, Need(needs[u % needs.size()]), 1e-3, &t);
            // the property
            std::size_t bad = 0;
            WB::ForEachBounded(m, t, [&](WB::Block, const WB::Bound& b, const C::Weight& w) { bad += b.Within(w.mu) ? 0 : 1; },
                               [&](const WB::Bound& b, double v) { bad += b.Within(v) ? 0 : 1; });
            REQUIRE(bad == 0);
        }
        // pinned: never moved, mean or variance (the prior's, from the load)
        std::size_t pinnedMoved = 0, notPrior = 0;
        for (std::size_t k = 0; k < C::K; ++k) {
            for (std::size_t j = 0; j < C::J; ++j) {
                if (!t.Theta(k, j).Fixed()) continue;
                pinnedMoved += Bits(m.Th(k, j).mu) != Bits(start.Th(k, j).mu) || Bits(m.Th(k, j).var) != Bits(start.Th(k, j).var);
                notPrior += Bits(m.Th(k, j).var) != Bits(WB::kPinnedVar) ? 1u : 0u;
                if (m.HasStrength()) {
                    const auto& a = m.strength[k * C::J + j];
                    const auto& b = start.strength[k * C::J + j];
                    pinnedMoved += Bits(a.mu) != Bits(b.mu) || Bits(a.var) != Bits(b.var);
                    notPrior += Bits(a.var) != Bits(WB::kPinnedVar) ? 1u : 0u;
                }
            }
        }
        CHECK(pinnedMoved == 0);
        CHECK(notPrior == 0);
        // the recent rows learn free
        for (std::size_t f = 0; f < m.recent.size(); ++f) {
            for (std::size_t j = 0; j < C::J; ++j) {
                sw.recentMoved += Bits(m.recent[f].theta[j].mu) != Bits(start.recent[f].theta[j].mu) ? 1u : 0u;
                sw.recentBelow += m.recent[f].theta[j].mu < 0.0 && !t.Theta(0, j).Free() ? 1u : 0u;
            }
        }
        sw.atLower = WB::Count(m, t).atBound;
        return sw;
    }

    /// A presence+strength model with recent rows (the shipped one is
    /// graded with no strength block): every block the update moves.
    C::Model StrengthModel()
    {
        C::Model m = Bootstrap::PriorModel();
        m.grading = C::Grading::PresenceStrength;
        m.strength.assign(C::K * C::J, C::Weight{ -0.1, 0.09 });
        for (const auto fam : { Effect::Col::restore, Effect::Col::kind_potion, Effect::Col::fortify_skill }) {
            C::RecentRow rr;
            rr.col = static_cast<std::uint16_t>(fam);
            rr.tau = 5.0;
            rr.theta.assign(C::J, C::Weight{ -0.05, 0.09 });
            rr.strength.assign(C::J, C::Weight{ 0.02, 0.09 });
            m.recent.push_back(std::move(rr));
        }
        // a few family weights off 0 and buff weights below it, as a load sees
        m.Th(Need(Needs::NeedId::in_combat), Col(Effect::Col::fortify_combat)).mu = 0.9;
        m.Th(Need(Needs::NeedId::combat_onset), Col(Effect::Col::fortify_skill_destruction)).mu = -0.3;
        return m;
    }
}

TEST_CASE("weight bounds: the update never moves a pinned weight nor leaves a bounded one below its bound")
{
    for (std::uint64_t seed : { 1ull, 2ull, 3ull }) {
        INFO("seed " << seed);
        const auto a = RunProperty(ShippedRaw(), seed, 400, false);
        CHECK(a.moved > 0);
        const auto b = RunProperty(StrengthModel(), seed + 100, 400, false);
        CHECK(b.moved > 0);
    }
    // Every pick against the buffs: unbounded, their weights would sink below
    // 0; bounded, they sit on 0.
    const auto c = RunProperty(ShippedRaw(), 7, 600, true);
    const auto d = RunProperty(StrengthModel(), 8, 600, true);
    MESSAGE("against the buffs: " << c.atLower << " (graded) and " << d.atLower << " (strength) bounded means on their bound");
    CHECK(c.atLower > 0);
    CHECK(d.atLower > 0);
    // the recent rows are not bounded: they learn, below 0 on a buff column too
    CHECK(c.recentMoved > 0);
    CHECK(d.recentMoved > 0);
    CHECK(d.recentBelow > 0);

    // ... and the same sequence without the bounds does sink them (the
    // property is the bounds', not the data's).
    C::Model m = StrengthModel();
    const std::size_t k = Need(Needs::NeedId::in_combat);
    const std::size_t j = Col(Effect::Col::fortify_skill_destruction);
    std::array<double, C::K> n{};
    n[k] = 1.0;
    C::Member buff, plain;
    const std::vector<C::SparseCol> capBuff{ { static_cast<std::uint16_t>(j), 0.8 } };
    const std::vector<C::SparseCol> capPlain{ { static_cast<std::uint16_t>(Col(Effect::Col::restore_health)), 0.8 } };
    buff.attr = C::MakeAttr(m.grading, capBuff, {});
    plain.attr = C::MakeAttr(m.grading, capPlain, {});
    buff.form = 1;
    plain.form = 2;
    const std::vector<C::Member> set{ buff, plain };
    C::Model held = m;
    WB::Clamp(held, WB::Shipped());
    C::Model free = held;
    // One step from the same state: the same P, so the same variance step;
    // only the mean is projected.
    (void)C::Update(free, C::MakeTick(free, n, {}), set, 1);
    (void)C::Update(held, C::MakeTick(held, n, {}), set, 1, &WB::Shipped());
    CHECK(free.Th(k, j).mu < 0.0);
    CHECK(held.Th(k, j).mu == 0.0);
    CHECK(Bits(held.Th(k, j).var) == Bits(free.Th(k, j).var));
    for (int i = 0; i < 50; ++i) {
        (void)C::Update(free, C::MakeTick(free, n, {}), set, 1);
        (void)C::Update(held, C::MakeTick(held, n, {}), set, 1, &WB::Shipped());
    }
    CHECK(free.Th(k, j).mu < -0.5);
    CHECK(held.Th(k, j).mu == 0.0);
    CHECK(held.Th(k, j).var < m.Th(k, j).var);   // the evidence still counts
    // a pinned weight: the free model moves it, the bounded one does not
    const std::size_t fam = Col(Effect::Col::fortify_skill);
    const std::vector<C::SparseCol> capFam{ { static_cast<std::uint16_t>(fam), 0.8 }, { static_cast<std::uint16_t>(j), 0.8 } };
    C::Member famBuff = buff;
    famBuff.attr = C::MakeAttr(m.grading, capFam, {});
    const std::vector<C::Member> set2{ famBuff, plain };
    C::Model free2 = m, held2 = held;
    const C::Weight pinnedStart = held2.Th(k, fam);
    for (int i = 0; i < 20; ++i) {
        (void)C::Update(free2, C::MakeTick(free2, n, {}), set2, 0);
        const auto res = C::Update(held2, C::MakeTick(held2, n, {}), set2, 0, &WB::Shipped());
        CHECK(res.weightsMoved > 0);
        C::GrowNeed(held2, k, 0.01, &WB::Shipped());
    }
    CHECK(free2.Th(k, fam).mu > 0.0);
    CHECK(Bits(held2.Th(k, fam).mu) == Bits(pinnedStart.mu));
    CHECK(Bits(held2.Th(k, fam).var) == Bits(pinnedStart.var));
    CHECK(held2.Th(k, j).mu > 0.0);   // the evidence for the buff lands on its own column
}

namespace
{
    /// The engine B pinned rows (EngineBPinTests.cpp): a health potion, a
    /// fire spell, a summon, a heal for others, and a held row.
    std::vector<C::Member> PinRows(const C::Model& m)
    {
        using E = Effect::Col;
        auto c16 = [](E c) { return static_cast<std::uint16_t>(c); };
        const std::vector<std::vector<C::SparseCol>> caps{
            { { c16(E::restore), 0.6 }, { c16(E::restore_health), 0.8 } },
            { { c16(E::damage), 0.7 }, { c16(E::damage_health_fire), 0.9 } },
            { { c16(E::summon), 1.0 }, { c16(E::summon_creature), 1.0 } },
            { { c16(E::restore_health_other), 0.9 }, { c16(E::restore), 0.4 } },
        };
        const std::vector<std::vector<C::SparseCol>> cross{
            { { c16(E::overshoot_health), -0.2 } }, {}, {}, { { c16(E::stack_count), 0.3 } },
        };
        std::vector<C::Member> set;
        for (std::size_t i = 0; i < caps.size(); ++i) {
            C::Member mb;
            mb.attr = C::MakeAttr(m.grading, caps[i], cross[i]);
            mb.covered = std::array<double, 4>{ 0.0, 0.25, 0.5, 0.0 }[i];
            mb.form = 0x1000u + static_cast<std::uint32_t>(i);
            mb.offPage = i == 3;
            mb.bMu = std::array<double, 4>{ 0.31, -0.12, 0.05, 0.0 }[i];
            mb.bVar = std::array<double, 4>{ 0.08, 0.15, 0.2, 0.25 }[i];
            mb.feat[static_cast<std::size_t>(C::Feature::eligible)] = 1.0;
            set.push_back(mb);
        }
        C::Member held = set[0];
        held.form = 0x2000u;
        held.offPage = true;
        held.covered = 0.0;
        held.bMu = 0.0;
        held.bVar = 0.25;
        held.feat = {};
        set.push_back(held);
        return set;
    }
}

TEST_CASE("weight bounds: switched off is the update before the bounds; on, the engine B pins move only by the load clamp")
{
    const C::Model raw = ShippedRaw();
    std::array<double, C::K> n{};
    n[Need(Needs::NeedId::health_deficit)] = 0.6;
    n[Need(Needs::NeedId::magicka_deficit)] = 0.3;
    n[Need(Needs::NeedId::in_combat)] = 1.0;
    n[Need(Needs::NeedId::ally_injured)] = 0.7;
    std::vector<double> r(raw.recent.size(), 0.0);
    if (!r.empty()) r[0] = 0.45;
    if (r.size() > 3) r[3] = 0.12;
    const auto set = PinRows(raw);

    for (const std::size_t chosen : { std::size_t{ 0 }, std::size_t{ 1 }, std::size_t{ 3 } }) {
        INFO("chosen " << chosen);
        // off: no table and a null table are the same code
        C::Model a = raw, b = raw;
        const auto ra = C::Update(a, C::MakeTick(a, n, r), set, chosen);
        const auto rb = C::Update(b, C::MakeTick(b, n, r), set, chosen, nullptr);
        SameModel(a, b);
        REQUIRE(ra.P.size() == rb.P.size());
        for (std::size_t i = 0; i < ra.P.size(); ++i) CHECK(Bits(ra.P[i]) == Bits(rb.P[i]));

        // on: the pinned rows carry no bounded column, so the update reads and
        // moves the same weights; the clamped start is the only difference.
        C::Model on = raw;
        WB::Clamp(on, WB::Shipped());
        const auto ro = C::Update(on, C::MakeTick(on, n, r), set, chosen, &WB::Shipped());
        CHECK(Bits(ro.logpChosen) == Bits(ra.logpChosen));
        CHECK(ro.weightsMoved == ra.weightsMoved);
        REQUIRE(ro.P.size() == ra.P.size());
        for (std::size_t i = 0; i < ro.P.size(); ++i) CHECK(Bits(ro.P[i]) == Bits(ra.P[i]));
        REQUIRE(ro.b.size() == ra.b.size());
        for (std::size_t i = 0; i < ro.b.size(); ++i) {
            CHECK(Bits(ro.b[i].dPrec) == Bits(ra.b[i].dPrec));
            CHECK(Bits(ro.b[i].grad) == Bits(ra.b[i].grad));
        }
        C::Model offThenClamp = a;
        WB::Clamp(offThenClamp, WB::Shipped());
        SameModel(offThenClamp, on);
    }

    // The score of a row with no bounded column is the same under the clamp.
    C::Model on = raw;
    WB::Clamp(on, WB::Shipped());
    const auto tRaw = C::MakeTick(raw, n, r);
    const auto tOn = C::MakeTick(on, n, r);
    for (const auto& mb : set) {
        C::RowExtra x;
        x.covered = mb.covered;
        x.bMu = mb.bMu;
        x.bVar = mb.bVar;
        x.feat = mb.feat;
        x.offPage = mb.offPage;
        const auto s1 = C::Score(raw, tRaw, mb.attr, x);
        const auto s2 = C::Score(on, tOn, mb.attr, x);
        CHECK(Bits(s1.mu) == Bits(s2.mu));
        CHECK(Bits(s1.var) == Bits(s2.var));
    }
}

TEST_CASE("weight bounds: the play impact of the clamp on the 0.24.64 bootstrap (a fortify potion at a fight's start)")
{
    // Not a gate: the numbers the 0.24.65 commit reports. A fortify potion's
    // need part, cap 1 in its specific column (the family column reads the
    // same, max over its specifics), under pinned fight contexts.
    const C::Model raw = ShippedRaw();
    C::Model on = raw;
    WB::Clamp(on, WB::Shipped());
    auto needPart = [](const C::Model& m, const std::array<double, C::K>& n, Effect::Col fam, Effect::Col spec) {
        const auto t = C::MakeTick(m, n, {});
        const std::vector<C::SparseCol> cap{ { static_cast<std::uint16_t>(fam), 1.0 },
                                             { static_cast<std::uint16_t>(spec), 1.0 },
                                             { static_cast<std::uint16_t>(Effect::Col::kind_potion), 1.0 } };
        return C::NeedTerms(t, C::MakeAttr(m.grading, cap, {})).mu;
    };
    std::array<double, C::K> start{};
    start[Need(Needs::NeedId::in_combat)] = 1.0;
    start[Need(Needs::NeedId::combat_onset)] = 1.0;
    const double dRaw = needPart(raw, start, Effect::Col::fortify_skill, Effect::Col::fortify_skill_destruction);
    const double dOn = needPart(on, start, Effect::Col::fortify_skill, Effect::Col::fortify_skill_destruction);
    const double hRaw = needPart(raw, start, Effect::Col::fortify_vital, Effect::Col::fortify_vital_health);
    const double hOn = needPart(on, start, Effect::Col::fortify_vital, Effect::Col::fortify_vital_health);
    MESSAGE("fight start: Fortify Destruction " << dRaw << " -> " << dOn << ", Fortify Health " << hRaw << " -> " << hOn);
    CHECK(dRaw - dOn > 0.8);
    CHECK(hRaw - hOn > 0.9);
}

TEST_CASE("weight bounds: a recent row learns below 0 on a buff column with the bounds on (a second one is worth less)")
{
    C::Model m = StrengthModel();
    WB::Clamp(m, WB::Shipped());
    REQUIRE(m.recent.size() == 3);
    const std::size_t famRow = 2;   // recent_fortify_skill
    REQUIRE(m.recent[famRow].col == Col(Effect::Col::fortify_skill));
    const std::size_t j = Col(Effect::Col::fortify_skill_destruction);
    const std::size_t fam = Col(Effect::Col::fortify_skill);
    m.recent[famRow].theta[j] = C::Weight{ 0.0, 0.09 };
    m.recent[famRow].theta[fam] = C::Weight{ 0.0, 0.09 };
    std::array<double, C::K> n{};
    n[Need(Needs::NeedId::in_combat)] = 1.0;
    std::vector<double> r(m.recent.size(), 0.0);
    r[famRow] = 1.0;   // just drank a Fortify Destruction potion
    C::Member again, other;
    const std::vector<C::SparseCol> capAgain{ { static_cast<std::uint16_t>(fam), 0.8 }, { static_cast<std::uint16_t>(j), 0.8 } };
    const std::vector<C::SparseCol> capOther{ { static_cast<std::uint16_t>(Col(Effect::Col::restore_health)), 0.8 } };
    again.attr = C::MakeAttr(m.grading, capAgain, {});
    other.attr = C::MakeAttr(m.grading, capOther, {});
    again.form = 1;
    other.form = 2;
    const std::vector<C::Member> set{ again, other };
    for (int i = 0; i < 20; ++i) (void)C::Update(m, C::MakeTick(m, n, r), set, 1, &WB::Shipped());
    CHECK(m.recent[famRow].theta[j].mu < -0.1);     // the specific column: below 0
    CHECK(m.recent[famRow].theta[fam].mu < -0.1);   // the family column: not pinned on a recent row
    CHECK(m.Th(Need(Needs::NeedId::in_combat), j).mu >= 0.0);     // the theta row: never below its bound
    CHECK(m.Th(Need(Needs::NeedId::in_combat), fam).mu == 0.0);   // pinned
    CHECK(Bits(m.Th(Need(Needs::NeedId::in_combat), fam).var) == Bits(WB::kPinnedVar));
}

TEST_CASE("weight bounds: a pinned weight's variance is the prior's from the load; a fortify potion's sd at a fight's start")
{
    // The 0.24.64 bootstrap's pinned family weights that carried the lift had
    // variance 0.87 - 0.98: in the sd (the challenger hold, the wildcard
    // draw) of every potion of the family. Reset to the prior's 0.09 on load.
    const C::Model raw = ShippedRaw();
    C::Model meansOnly = raw;   // the 0.24.65 clamp before 2026-12-07: means only
    {
        const auto& t = WB::Shipped();
        WB::ForEachBounded(meansOnly, t, [](WB::Block, const WB::Bound& b, C::Weight& w) { w.mu = b.Project(w.mu); },
                           [](const WB::Bound& b, double& v) { v = b.Project(v); });
    }
    C::Model on = raw;
    WB::Clamp(on, WB::Shipped());
    for (const auto [k, fam] : { std::pair{ Needs::NeedId::loadout_staff, Effect::Col::fortify_skill },
                                 std::pair{ Needs::NeedId::combat_onset, Effect::Col::fortify_skill },
                                 std::pair{ Needs::NeedId::boss_fight, Effect::Col::fortify_skill },
                                 std::pair{ Needs::NeedId::magicka_burn, Effect::Col::fortify_skill },
                                 std::pair{ Needs::NeedId::in_combat, Effect::Col::fortify_combat },
                                 std::pair{ Needs::NeedId::combat_onset, Effect::Col::fortify_vital },
                                 std::pair{ Needs::NeedId::boss_fight, Effect::Col::fortify_vital } }) {
        INFO(Needs::kNeeds[Need(k)].id << " x " << Effect::kColumns[Col(fam)].id);
        MESSAGE("file variance " << raw.Th(Need(k), Col(fam)).var);
        CHECK(raw.Th(Need(k), Col(fam)).var > 0.8);
        CHECK(meansOnly.Th(Need(k), Col(fam)).var == raw.Th(Need(k), Col(fam)).var);
        CHECK(Bits(on.Th(Need(k), Col(fam)).var) == Bits(WB::kPinnedVar));
    }

    // A Fortify Destruction potion (cap 1 in the family and its column, a
    // potion) at a fight's start: in_combat and combat_onset, with a staff or
    // with Destruction in hand (skill_matches_hand 1 then). b: the prior's.
    auto sd = [](const C::Model& m, Needs::NeedId hand, bool match) {
        std::array<double, C::K> n{};
        n[Need(Needs::NeedId::in_combat)] = 1.0;
        n[Need(Needs::NeedId::combat_onset)] = 1.0;
        n[Need(hand)] = 1.0;
        const auto t = C::MakeTick(m, n, {});
        const std::vector<C::SparseCol> cap{ { static_cast<std::uint16_t>(Effect::Col::fortify_skill), 1.0 },
                                             { static_cast<std::uint16_t>(Effect::Col::fortify_skill_destruction), 1.0 },
                                             { static_cast<std::uint16_t>(Effect::Col::kind_potion), 1.0 } };
        std::vector<C::SparseCol> cross;
        if (match) cross.emplace_back(static_cast<std::uint16_t>(Effect::Col::skill_matches_hand), 1.0);
        C::RowExtra x;
        x.bVar = Bootstrap::kVarB;
        const auto attr = C::MakeAttr(m.grading, cap, cross);
        return std::pair{ std::sqrt(C::NeedTerms(t, attr).var), C::Score(m, t, attr, x, false).Sd() };
    };
    const auto staffRaw = sd(raw, Needs::NeedId::loadout_staff, false);
    const auto staffMeans = sd(meansOnly, Needs::NeedId::loadout_staff, false);
    const auto staffOn = sd(on, Needs::NeedId::loadout_staff, false);
    const auto destRaw = sd(raw, Needs::NeedId::loadout_destruction, true);
    const auto destMeans = sd(meansOnly, Needs::NeedId::loadout_destruction, true);
    const auto destOn = sd(on, Needs::NeedId::loadout_destruction, true);
    MESSAGE("Fortify Destruction potion at a fight's start, sd (need part / with b): staff "
            << staffMeans.first << " / " << staffMeans.second << " -> " << staffOn.first << " / " << staffOn.second
            << "; Destruction in hand " << destMeans.first << " / " << destMeans.second << " -> " << destOn.first
            << " / " << destOn.second);
    // the means-only clamp leaves sd as the file has it
    CHECK(staffMeans.second == staffRaw.second);
    CHECK(destMeans.second == destRaw.second);
    // the reset narrows it: three pinned family weights (staff: loadout_staff,
    // combat_onset; in_combat x fortify_skill was not lifted) lose ~0.9 each
    CHECK(staffOn.second < staffMeans.second);
    CHECK(destOn.second < destMeans.second);
    CHECK(staffMeans.first * staffMeans.first - staffOn.first * staffOn.first > 1.0);
    CHECK(destMeans.first * destMeans.first - destOn.first * destOn.first > 0.5);
    // ... and the update never changes a pinned variance (the property test
    // above; one more pick here on the family)
    C::Model live = on;
    std::array<double, C::K> n{};
    n[Need(Needs::NeedId::combat_onset)] = 1.0;
    C::Member pot, plain;
    const std::vector<C::SparseCol> capPot{ { static_cast<std::uint16_t>(Effect::Col::fortify_skill), 1.0 },
                                            { static_cast<std::uint16_t>(Effect::Col::fortify_skill_destruction), 1.0 } };
    const std::vector<C::SparseCol> capPlain{ { static_cast<std::uint16_t>(Effect::Col::restore_health), 1.0 } };
    pot.attr = C::MakeAttr(live.grading, capPot, {});
    plain.attr = C::MakeAttr(live.grading, capPlain, {});
    pot.form = 1;
    plain.form = 2;
    const std::vector<C::Member> set{ pot, plain };
    for (int i = 0; i < 10; ++i) {
        (void)C::Update(live, C::MakeTick(live, n, {}), set, 0, &WB::Shipped());
        C::GrowNeed(live, Need(Needs::NeedId::combat_onset), 0.01, &WB::Shipped());
    }
    CHECK(Bits(live.Th(Need(Needs::NeedId::combat_onset), Col(Effect::Col::fortify_skill)).var) == Bits(WB::kPinnedVar));
    CHECK(live.Th(Need(Needs::NeedId::combat_onset), Col(Effect::Col::fortify_skill)).mu == 0.0);
}

TEST_CASE("weight bounds: FitPrior::kSigmaDense is fitlib.Model's sig_dense")
{
    // make_weight_bounds.py --check catches a stale header; this reads the
    // fit's source on every build too: the default in the signature of
    // `class Model`'s __init__, as the generator's ast walk does (not the
    // first `sig_dense=` anywhere in the file).
    std::string src = ReadFile("tools/fit/fitlib.py");
    src.erase(std::remove(src.begin(), src.end(), '\r'), src.end());
    const auto cls = src.find("\nclass Model:");
    REQUIRE(cls != std::string::npos);
    const auto init = src.find("def __init__(", cls);
    REQUIRE(init != std::string::npos);
    REQUIRE(src.find("\nclass ", cls + 1) > init);   // Model's own __init__
    const auto end = src.find("):", init);            // the signature's end
    REQUIRE(end != std::string::npos);
    const std::string sig = src.substr(init, end - init);
    std::size_t at = std::string::npos, found = 0;
    for (std::size_t pos = sig.find("sig_dense="); pos != std::string::npos; pos = sig.find("sig_dense=", pos + 1)) {
        const char before = sig[pos - 1];
        if (before != ' ' && before != ',' && before != '(') continue;   // not some_sig_dense=
        at = pos;
        ++found;
    }
    REQUIRE(found == 1);
    CHECK(std::stod(sig.substr(at + std::strlen("sig_dense="))) == FitPrior::kSigmaDense);
    CHECK(Bootstrap::kPrecisionDense == 1.0 / (FitPrior::kSigmaDense * FitPrior::kSigmaDense));
}
