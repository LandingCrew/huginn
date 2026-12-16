// skill_matches_hand (0.24.65): a potion or food whose fortify column matches
// what is in hand (core/CrossFeatures.h SkillMatchesHand). The truth table is
// tools/fit/synth.py's (test_synth.py SkillMatchesHand, branch buff-pairs):
// the game's value must equal the offline fit's for the same cap and needs.
// Then the plumbing: the log's cross-feature, a(i), a bootstrap without the
// column (theta at the prior, 0), the online update and the THTA key.

#include "core/Bootstrap.h"
#include "core/ChoiceCosave.h"
#include "core/ChoiceScore.h"
#include "core/ChoiceUpdate.h"
#include "core/CrossFeatures.h"
#include "core/DecisionLog.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace Huginn::Core;
namespace C = Huginn::Core::Choice;
namespace DL = Huginn::Core::DecisionLog;
using Effect::Col;
using Effect::Kind;
using Needs::NeedId;

namespace
{
    using NeedArray = std::array<float, Needs::kNeedCount>;

    NeedArray On(std::initializer_list<std::pair<NeedId, float>> needs)
    {
        NeedArray n{};
        for (const auto& [id, v] : needs) n[static_cast<std::size_t>(id)] = v;
        return n;
    }

    Effect::Cap CapOf(std::initializer_list<std::pair<Col, float>> cols)
    {
        Effect::Cap c;
        for (const auto& [col, v] : cols) c.push_back(Effect::Value{ col, v });
        std::sort(c.begin(), c.end(), [](const Effect::Value& a, const Effect::Value& b) { return a.col < b.col; });
        return c;
    }

    // test_synth.py's caps (family column beside the specific, as the catalog has it)
    const Effect::Cap kFD = CapOf({ { Col::fortify_skill, 0.6f }, { Col::fortify_skill_destruction, 0.6f } });
    const Effect::Cap kF1H = CapOf({ { Col::fortify_skill, 0.5f }, { Col::fortify_skill_one_handed, 0.5f } });
    const Effect::Cap kMarksman = CapOf({ { Col::fortify_skill, 0.5f }, { Col::fortify_skill_archery, 0.5f } });
    const Effect::Cap kBlock = CapOf({ { Col::fortify_skill, 0.4f }, { Col::fortify_skill_block, 0.4f } });
    const Effect::Cap kUnarmed = CapOf({ { Col::fortify_combat, 0.5f }, { Col::fortify_combat_unarmed, 0.5f } });
    // a Welkynd-stone-like item: several columns, one of them matched
    const Effect::Cap kWelkynd = CapOf({ { Col::fortify_skill, 0.3f },
                                         { Col::fortify_skill_destruction, 0.3f },
                                         { Col::fortify_skill_conjuration, 0.3f },
                                         { Col::restore_magicka, 0.5f } });

    std::string ReadFile(const std::string& rel)
    {
        std::ifstream in(std::string(HUGINN_REPO_ROOT) + "/" + rel, std::ios::binary);
        REQUIRE_MESSAGE(in.good(), "cannot open " << rel);
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    constexpr auto kSmhCol = static_cast<std::uint16_t>(Col::skill_matches_hand);
    /// The bootstrap shipped until 0.24.64, which predates the column.
    constexpr const char* kFile0_24_64 = "tests/core/fixtures/bootstrap/Huginn_Bootstrap_0.24.64.json";
    constexpr auto kSmhX = static_cast<std::size_t>(DL::Cross::skill_matches_hand);
}

// ---------------------------------------------------------------------------
// The definition: synth.py's truth table
// ---------------------------------------------------------------------------

TEST_CASE("skill_matches_hand: two hands, sword + destruction (synth: test_two_hands_sword_and_destruction)")
{
    const auto n = On({ { NeedId::loadout_one_handed, 1.0f }, { NeedId::loadout_destruction, 1.0f }, { NeedId::in_combat, 1.0f } });
    CHECK(Effect::SkillMatchesHand(kFD, n) == 1.0f);
    CHECK(Effect::SkillMatchesHand(kF1H, n) == 1.0f);
    CHECK(Effect::SkillMatchesHand(kMarksman, n) == 0.0f);
    CHECK(Effect::SkillMatchesHand(kBlock, n) == 0.0f);
}

TEST_CASE("skill_matches_hand: one hand (synth: test_one_hand)")
{
    const auto destro = On({ { NeedId::loadout_destruction, 1.0f } });
    CHECK(Effect::SkillMatchesHand(kFD, destro) == 1.0f);
    CHECK(Effect::SkillMatchesHand(kF1H, destro) == 0.0f);
    CHECK(Effect::SkillMatchesHand(kWelkynd, destro) == 1.0f);   // any matched column
    CHECK(Effect::SkillMatchesHand(kBlock, On({ { NeedId::loadout_shield, 1.0f } })) == 1.0f);
    CHECK(Effect::SkillMatchesHand(kMarksman, On({ { NeedId::loadout_archery, 1.0f } })) == 1.0f);
    CHECK(Effect::SkillMatchesHand(kUnarmed, On({ { NeedId::hands_empty, 1.0f } })) == 1.0f);
    // every pair of synth.py HAND_SKILL, and nothing across pairs
    for (const auto& [need, col] : Effect::kHandSkill) {
        const auto n = On({ { need, 1.0f } });
        for (const auto& [need2, col2] : Effect::kHandSkill) {
            INFO(Needs::kNeeds[static_cast<std::size_t>(need)].id << " x " << Effect::Name(col2));
            CHECK(Effect::SkillMatchesHand(CapOf({ { col2, 0.5f } }), n) == (col2 == col ? 1.0f : 0.0f));
        }
    }
}

TEST_CASE("skill_matches_hand: nothing matches (synth: test_nothing_matches)")
{
    CHECK(Effect::SkillMatchesHand(kFD, NeedArray{}) == 0.0f);                                     // no hand
    CHECK(Effect::SkillMatchesHand(kFD, On({ { NeedId::loadout_destruction, 0.4f } })) == 0.0f);   // below HAND_ON
    CHECK(Effect::SkillMatchesHand(kFD, On({ { NeedId::loadout_destruction, 0.5f } })) == 1.0f);   // at HAND_ON
    // a staff and the quarterstaff match nothing
    for (const auto n : { NeedId::loadout_staff, NeedId::loadout_quarterstaff }) {
        for (const auto& cap : { kFD, kF1H, CapOf({ { Col::fortify_skill_two_handed, 1.0f } }) }) {
            CHECK(Effect::SkillMatchesHand(cap, On({ { n, 1.0f } })) == 0.0f);
        }
    }
    // the family column alone is not a match
    CHECK(Effect::SkillMatchesHand(CapOf({ { Col::fortify_skill, 1.0f } }), On({ { NeedId::loadout_destruction, 1.0f } })) ==
          0.0f);
    // a fortify_combat column other than unarmed matches no hand
    CHECK(Effect::SkillMatchesHand(CapOf({ { Col::fortify_combat_attack_damage, 1.0f } }),
                                   On({ { NeedId::loadout_one_handed, 1.0f }, { NeedId::hands_empty, 1.0f } })) == 0.0f);
}

TEST_CASE("skill_matches_hand: a narcotic matches nothing (0.24.66; synth: test_narcotic_matches_nothing)")
{
    // LoreRim's Skooma: Fortify One-Handed, Two-Handed and Unarmed for 3
    // minutes, Damage Maximum Magicka and Stamina for 30 (hg dump all,
    // 2026-12-06); a drug (OCF_AlchDrug), so the catalog gives it narcotic.
    const auto skooma = CapOf({ { Col::fortify_skill, 0.5f },
                                { Col::fortify_skill_one_handed, 0.5f },
                                { Col::fortify_skill_two_handed, 0.5f },
                                { Col::fortify_combat, 0.4f },
                                { Col::fortify_combat_unarmed, 0.4f },
                                { Col::narcotic, 1.0f } });
    for (const auto n : { NeedId::loadout_one_handed, NeedId::loadout_two_handed, NeedId::hands_empty }) {
        INFO(Needs::kNeeds[static_cast<std::size_t>(n)].id);
        CHECK(Effect::SkillMatchesHand(skooma, On({ { n, 1.0f } })) == 0.0f);
        CHECK(Effect::SkillMatchesHand(Kind::Potion, skooma, On({ { n, 1.0f } })) == 0.0f);
    }
    // a Fortify One-Handed potion still matches the sword; the same cap
    // with narcotic (a fortifying drink) does not
    const auto sword = On({ { NeedId::loadout_one_handed, 1.0f } });
    CHECK(Effect::SkillMatchesHand(kF1H, sword) == 1.0f);
    CHECK(Effect::SkillMatchesHand(CapOf({ { Col::fortify_skill, 0.5f },
                                            { Col::fortify_skill_one_handed, 0.5f },
                                            { Col::narcotic, 1.0f } }),
                                   sword) == 0.0f);
}

TEST_CASE("skill_matches_hand: only what the player drinks or eats (synth: SKILL_MATCH_KINDS)")
{
    const auto n = On({ { NeedId::loadout_destruction, 1.0f } });
    CHECK(Effect::SkillMatchesHand(Kind::Potion, kFD, n) == 1.0f);
    CHECK(Effect::SkillMatchesHand(Kind::Food, kFD, n) == 1.0f);
    for (const auto k : { Kind::Spell, Kind::Scroll, Kind::Poison, Kind::Weapon, Kind::Ammo, Kind::Armour, Kind::SoulGem,
                          Kind::Light }) {
        CHECK(Effect::SkillMatchesHand(k, kFD, n) == 0.0f);   // a Fortify Destruction circlet: not this column
    }
}

// ---------------------------------------------------------------------------
// The plumbing
// ---------------------------------------------------------------------------

TEST_CASE("skill_matches_hand: the log's cross-feature names its effects.csv column; covered keeps index 7")
{
    CHECK(static_cast<std::size_t>(DL::Cross::covered) == 7);
    CHECK(DL::kCrossColumns[kSmhX] == Col::skill_matches_hand);
    CHECK(Effect::Name(Col::skill_matches_hand) == "skill_matches_hand");
    CHECK(Effect::LevelOf(Col::skill_matches_hand) == Effect::Level::ItemFeature);
}

TEST_CASE("skill_matches_hand: a(i) carries it in every grading, beside the cap")
{
    std::array<float, DL::kCrossCount> x{};
    x[kSmhX] = 1.0f;
    for (const auto g : { C::Grading::Graded, C::Grading::Presence, C::Grading::PresenceStrength }) {
        const auto at = C::MakeAttr(g, &kFD, x);
        const auto it = std::find_if(at.a.begin(), at.a.end(), [](const auto& p) { return p.first == kSmhCol; });
        REQUIRE(it != at.a.end());
        CHECK(it->second == 1.0);
        CHECK(std::none_of(at.s.begin(), at.s.end(), [](const auto& p) { return p.first == kSmhCol; }));
        // 0: no entry at all
        const auto off = C::MakeAttr(g, &kFD, std::array<float, DL::kCrossCount>{});
        CHECK(std::none_of(off.a.begin(), off.a.end(), [](const auto& p) { return p.first == kSmhCol; }));
        CHECK(off.a.size() + 1 == at.a.size());
    }
}

TEST_CASE("skill_matches_hand: a bootstrap without the column (0.24.64's) -- theta at the prior, mu unchanged, sd up")
{
    const auto r = Bootstrap::Read(ReadFile(kFile0_24_64));
    REQUIRE(r.Ok());
    CHECK(std::find(r.doc->cols.begin(), r.doc->cols.end(), "skill_matches_hand") == r.doc->cols.end());
    const auto mapped = Bootstrap::MapToBuild(*r.doc);
    const auto& m = mapped.model;
    REQUIRE(m.theta.size() == C::K * C::J);
    for (std::size_t k = 0; k < C::K; ++k) {
        INFO(Needs::kNeeds[k].id);
        CHECK(m.Th(k, kSmhCol).mu == 0.0);                                         // no obvious pair
        CHECK(m.Th(k, kSmhCol).var == doctest::Approx(1.0 / Bootstrap::kPrecisionDense));
    }
    if (!m.bias.empty()) CHECK(m.bias[kSmhCol] == 0.0);
    for (const auto& rr : m.recent) CHECK(rr.theta[kSmhCol].mu == 0.0);

    // A Fortify Destruction potion in a fight's onset with Destruction in hand:
    // the column adds nothing to mu until it learns, and its variance to sd.
    std::array<double, C::K> n{};
    n[static_cast<std::size_t>(NeedId::combat_onset)] = 1.0;
    n[static_cast<std::size_t>(NeedId::loadout_destruction)] = 1.0;
    const auto tick = C::MakeTick(m, n, std::vector<double>(m.recent.size(), 0.0));
    std::array<float, DL::kCrossCount> x{};
    const auto cap = CapOf({ { Col::fortify_skill, 0.6f }, { Col::fortify_skill_destruction, 0.6f }, { Col::kind_potion, 1.0f } });
    const auto off = C::Score(m, tick, C::MakeAttr(m.grading, &cap, x), C::RowExtra{}, false);
    x[kSmhX] = 1.0f;
    const auto on = C::Score(m, tick, C::MakeAttr(m.grading, &cap, x), C::RowExtra{}, false);
    CHECK(on.mu == doctest::Approx(off.mu).epsilon(1e-12));
    CHECK(on.var == doctest::Approx(off.var + 2.0 / Bootstrap::kPrecisionDense));
}

TEST_CASE("skill_matches_hand: the shipped bootstrap (0.24.65, the 2026-12-11 fit) carries the column's weights")
{
    const auto r = Bootstrap::Read(ReadFile("configs/Huginn_Bootstrap.json"));
    REQUIRE(r.Ok());
    CHECK(std::find(r.doc->cols.begin(), r.doc->cols.end(), "skill_matches_hand") != r.doc->cols.end());
    const auto& m = Bootstrap::MapToBuild(*r.doc).model;
    const auto th = [&](NeedId k) { return m.Th(static_cast<std::size_t>(k), kSmhCol).mu; };
    CHECK(th(NeedId::combat_onset) == doctest::Approx(2.20004));
    CHECK(th(NeedId::in_combat) == doctest::Approx(1.07036));
    CHECK(th(NeedId::boss_fight) == doctest::Approx(0.45476));

    // A Fortify Destruction potion at a fight's onset: with Destruction in
    // hand it gains the column's weight under each need that is on (the
    // fight's two and loadout_destruction's own, small); the cap's terms are
    // the same either way.
    std::array<double, C::K> n{};
    n[static_cast<std::size_t>(NeedId::in_combat)] = 1.0;
    n[static_cast<std::size_t>(NeedId::combat_onset)] = 1.0;
    n[static_cast<std::size_t>(NeedId::loadout_destruction)] = 1.0;
    const auto tick = C::MakeTick(m, n, std::vector<double>(m.recent.size(), 0.0));
    std::array<float, DL::kCrossCount> x{};
    const auto cap = CapOf({ { Col::fortify_skill, 0.6f }, { Col::fortify_skill_destruction, 0.6f }, { Col::kind_potion, 1.0f } });
    const auto off = C::Score(m, tick, C::MakeAttr(m.grading, &cap, x), C::RowExtra{}, false);
    x[kSmhX] = 1.0f;
    const auto on = C::Score(m, tick, C::MakeAttr(m.grading, &cap, x), C::RowExtra{}, false);
    MESSAGE("Fortify Destruction at a fight's onset: mu " << off.mu << " without the match, " << on.mu << " with it");
    CHECK(th(NeedId::loadout_destruction) == doctest::Approx(0.0333349));
    CHECK(on.mu - off.mu == doctest::Approx(2.20004 + 1.07036 + 0.0333349));
}

TEST_CASE("skill_matches_hand: the online update learns it -- the matched potion picked over the other")
{
    C::Model m = Bootstrap::PriorModel();
    std::array<double, C::K> n{};
    constexpr auto kOnset = static_cast<std::size_t>(NeedId::combat_onset);
    constexpr auto kInCombat = static_cast<std::size_t>(NeedId::in_combat);
    n[kOnset] = 1.0;
    n[static_cast<std::size_t>(NeedId::loadout_destruction)] = 1.0;
    const auto tick = C::MakeTick(m, n, {});
    std::array<float, DL::kCrossCount> on{}, off{};
    on[kSmhX] = 1.0f;
    std::vector<C::Member> set(2);
    set[0].attr = C::MakeAttr(m.grading, &kFD, on);         // Fortify Destruction, matched
    set[0].form = 0x1;
    set[1].attr = C::MakeAttr(m.grading, &kMarksman, off);  // Fortify Marksman, not
    set[1].form = 0x2;
    const auto before = m.Th(kOnset, kSmhCol);
    const auto res = C::Update(m, tick, set, 0);
    CHECK(res.weightsMoved > 0);
    CHECK(m.Th(kOnset, kSmhCol).mu > before.mu);
    CHECK(m.Th(kOnset, kSmhCol).var < before.var);
    CHECK(m.Th(kInCombat, kSmhCol).mu == before.mu);   // a need that was off: untouched
}

TEST_CASE("skill_matches_hand: THTA keys it by name -- an old save lacks it (the file's value), a new one keeps it")
{
    namespace CC = ChoiceCosave;
    const auto key = Bootstrap::StableKey("theta", "combat_onset", "skill_matches_hand");
    const auto other = Bootstrap::StableKey("theta", "health_deficit", "restore_health");
    const std::vector<std::uint64_t> build{ other, key };

    // a save written before 0.24.65: no entry for the new column
    CC::MergeReport oldRep;
    const auto oldMerged = CC::MergeTheta(build, std::vector<CC::ThetaEntry>{ { other, 2.0, 0.1 } }, oldRep);
    CHECK(oldRep.applied == 1);
    CHECK(oldRep.fromFile == 1);
    CHECK(std::none_of(oldMerged.begin(), oldMerged.end(), [&](const CC::ThetaEntry& e) { return e.key == key; }));

    // a save that learned it: round trip and merge
    CC::ThetaRecord rec;
    rec.entries = { { other, 2.0, 0.1 }, { key, 0.42, 0.05 } };
    const auto back = CC::DecodeTheta(CC::EncodeTheta(rec), CC::kThetaVersion);
    REQUIRE(back.has_value());
    CC::MergeReport rep;
    const auto merged = CC::MergeTheta(build, back->entries, rep);
    CHECK(rep.applied == 2);
    CHECK(rep.unknown == 0);
    const auto it = std::find_if(merged.begin(), merged.end(), [&](const CC::ThetaEntry& e) { return e.key == key; });
    REQUIRE(it != merged.end());
    CHECK(it->mu == 0.42);
    CHECK(it->var == 0.05);
}
