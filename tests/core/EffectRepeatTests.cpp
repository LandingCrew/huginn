// Host tests for the effect repeat discount (0.24.61): core/EffectRepeat.h
// (which items share a kind and primary effect) and its use in the slot
// allocation (core/SlotAllocCore.h: the fill, the slot hold, the wildcard,
// overrides, the memoryless page the combat upsert reads).

#include "SlotAllocTestSupport.h"
#include "core/EffectRepeat.h"
#include "core/SlotAllocStateless.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

using namespace Huginn::Test;
using Huginn::Core::SlotAlloc::Allocate;
using Huginn::Core::SlotAlloc::LogScorePolicy;
namespace ER = Huginn::Core::EffectRepeat;
namespace E = Huginn::Core::Effect;

namespace
{
    using Col = E::Col;
    using Kind = E::Kind;

    std::vector<E::Value> Cap(std::initializer_list<std::pair<Col, float>> cols)
    {
        std::vector<E::Value> cap;
        for (const auto& [c, v] : cols) cap.push_back({ c, v });
        std::sort(cap.begin(), cap.end(), [](const E::Value& a, const E::Value& b) { return a.col < b.col; });
        return cap;
    }

    // A frost bolt, a fire bolt, a shock bolt: as an aimed destruction spell's cap(i) reads.
    std::vector<E::Value> Bolt(Col element, float v)
    {
        return Cap({ { Col::damage, v }, { element, v }, { Col::delivery_aimed, 1.0f }, { Col::hostile, 1.0f },
            { Col::timing_instant, 1.0f }, { Col::kind_spell, 1.0f }, { Col::school_destruction, 1.0f } });
    }

    const std::uint32_t kFrost = ER::PackKey(Kind::Spell, Col::damage_health_frost, false);
    const std::uint32_t kFire = ER::PackKey(Kind::Spell, Col::damage_health_fire, false);
    const std::uint32_t kShock = ER::PackKey(Kind::Spell, Col::damage_health_shock, false);
    const std::uint32_t kHealthPotion = ER::PackKey(Kind::Potion, Col::restore_health, false);

    SA::SlotRec Regular(std::int8_t priority)
    {
        SA::SlotRec s;
        s.classIndex = kRegular;
        s.regular = true;
        s.priority = priority;
        s.overrideAccept = 0;
        s.skipEquipped = false;
        s.wildcardsEnabled = false;
        return s;
    }

    SA::SlotRec Job(std::uint8_t cls, std::int8_t priority)
    {
        SA::SlotRec s = Regular(priority);
        s.classIndex = cls;
        s.regular = false;
        return s;
    }

    SA::CandidateRec Cand(std::uint32_t id, double score, std::uint32_t effectKey, std::uint32_t extraClasses = 0)
    {
        SA::CandidateRec c;
        c.formID = id;
        c.dedupKey = id;
        c.name = "C" + std::to_string(id);
        c.score = score;
        c.matchMask = (1u << kRegular) | extraClasses;
        c.capClass = static_cast<std::uint8_t>(id % 7);   // every row its own class: the class cap stays out of the way
        c.effectKey = effectKey;
        return c;
    }

    /// Regular keys, priorities n-1 .. 0 (key 0 filled first); the discount
    /// at its defaults (on, x0.5, the best one free).
    SA::Input Page(std::size_t keys, std::vector<SA::CandidateRec> cands)
    {
        SA::Input in;
        in.nowNs = 5'000'000'000'000LL;
        for (std::size_t k = 0; k < keys; ++k) in.slots.push_back(Regular(static_cast<std::int8_t>(keys - 1 - k)));
        in.candidates = std::move(cands);
        in.settings.keepSlotPositions = true;
        in.settings.holdSeatedItems = true;
        CHECK(in.settings.effectRepeat);
        CHECK(in.settings.effectDiscount == 0.5f);
        CHECK(in.settings.effectFree == 1u);
        return in;
    }

    std::vector<std::uint32_t> Shown(const SA::Input& in, const SA::Output& out)
    {
        std::vector<std::uint32_t> ids;
        for (const auto& p : SA::PageOf(in, out)) ids.push_back(p.formID);
        return ids;
    }

    /// Seat the page: key j's seat owner is the row with formID ids[j] (0 = none).
    void Seat(SA::Input& in, std::initializer_list<std::uint32_t> ids)
    {
        std::size_t j = 0;
        for (const auto id : ids) {
            in.memory.seats[j] = id;    // dedupKey == formID in these tests
            in.memory.lastPlaced[j] = id;
            ++j;
        }
    }

    const SA::Event* GaveWay(const SA::Output& out)
    {
        for (const auto& e : out.events) {
            if (e.kind == SA::EventKind::HoldGaveWay) return &e;
        }
        return nullptr;
    }
}  // namespace

// -----------------------------------------------------------------------------
// The cluster key (core/EffectRepeat.h)
// -----------------------------------------------------------------------------

TEST_CASE("effect repeat key: frost spells share one, fire and shock do not")
{
    const auto ice = ER::KeyOf(Bolt(Col::damage_health_frost, 0.75f), Kind::Spell);
    const auto shiv = ER::KeyOf(Bolt(Col::damage_health_frost, 0.4f), Kind::Spell);
    CHECK(ice == kFrost);
    CHECK(shiv == kFrost);
    CHECK(ER::KeyOf(Bolt(Col::damage_health_fire, 0.75f), Kind::Spell) == kFire);
    CHECK(ER::KeyOf(Bolt(Col::damage_health_shock, 0.75f), Kind::Spell) == kShock);
    CHECK(ice != ER::kExempt);
    CHECK(ER::Describe(ice) == "Spell damage_health_frost");
}

TEST_CASE("effect repeat key: the primary effect is the costliest one, not cap(i)'s largest value")
{
    // Eruption (the review, 2026-12-06): fire damage with a stagger rider. cap(i)
    // is a percentile per column, and the stagger's small population put the
    // rider above the damage (0.15 against 0.13): by the largest value it was a
    // repeat of the shock spells. Its costliest effect is the fire damage.
    const auto eruption = Cap({ { Col::damage, 0.13f }, { Col::damage_health_fire, 0.13f }, { Col::control, 0.15f },
        { Col::control_stagger, 0.15f }, { Col::delivery_aimed, 1.0f }, { Col::hostile, 1.0f } });
    CHECK(ER::ClusterColumn(eruption, Kind::Spell, Col::_Count) == Col::control_stagger);   // rule 3, the old reading
    CHECK(ER::ClusterColumn(eruption, Kind::Spell, Col::damage_health_fire) == Col::damage_health_fire);
    CHECK(ER::KeyOf(eruption, Kind::Spell, Col::damage_health_fire) == kFire);
    // Frostbite: frost 0.078 against a paralysis rider at 0.134.
    const auto frostbite = Cap({ { Col::damage, 0.078f }, { Col::damage_health_frost, 0.078f }, { Col::control, 0.134f },
        { Col::control_paralysis, 0.134f }, { Col::delivery_aimed, 1.0f }, { Col::hostile, 1.0f } });
    CHECK(ER::KeyOf(frostbite, Kind::Spell, Col::damage_health_frost) == kFrost);
}

TEST_CASE("effect repeat key: the primary effect resolves to a column cap(i) holds")
{
    // A heal cast at someone else: its costliest row is Restore Health, which
    // cap(i) carries as restore_health_other (0.24.31).
    const auto healOther = Cap({ { Col::restore, 0.4f }, { Col::restore_health_other, 0.4f },
        { Col::delivery_touch, 1.0f } });
    CHECK(ER::ClusterColumn(healOther, Kind::Spell, Col::restore_health) == Col::restore_health_other);
    // A family column (an effect the classifier knows only by its family):
    // the largest specific of that family.
    const auto mixed = Cap({ { Col::damage, 0.5f }, { Col::damage_health_shock, 0.2f }, { Col::damage_health_fire, 0.4f },
        { Col::control_stagger, 0.9f } });
    CHECK(ER::ClusterColumn(mixed, Kind::Spell, Col::damage) == Col::damage_health_fire);
    // ...and a family with no specific in cap(i) is the family itself.
    const auto bare = Cap({ { Col::damage, 0.5f }, { Col::control_stagger, 0.9f } });
    CHECK(ER::ClusterColumn(bare, Kind::Spell, Col::damage) == Col::damage);
    // A self_harm primary (a drink's cost) is never the effect: rule 3.
    const auto skooma = Cap({ { Col::restore_stamina, 0.4f }, { Col::self_harm_health, 0.9f }, { Col::kind_potion, 1.0f } });
    CHECK(ER::ClusterColumn(skooma, Kind::Potion, Col::self_harm_health) == Col::restore_stamina);
    // A modifier is not an effect: rule 3.
    CHECK(ER::ClusterColumn(skooma, Kind::Potion, Col::kind_potion) == Col::restore_stamina);
    // A summon primary is exempt, whatever else the spell does.
    const auto fylgja = Cap({ { Col::summon, 0.3f }, { Col::summon_creature, 0.3f }, { Col::damage_magicka, 0.6f } });
    CHECK(ER::KeyOf(fylgja, Kind::Spell, Col::summon_creature) == ER::kExempt);
    CHECK(ER::KeyOf(fylgja, Kind::Spell, Col::_Count) != ER::kExempt);   // rule 3 read the rider
}

TEST_CASE("effect repeat key: CostliestColumn reads the game's per-effect cost of the kept rows")
{
    E::ItemRecord item;
    item.kind = Kind::Spell;
    E::ItemMapping m;
    auto row = [&](Col col, float cost, bool kept) {
        E::EffectRow r;
        r.cost = cost;
        r.index = static_cast<std::uint32_t>(item.effects.size());
        item.effects.push_back(r);
        E::RowOutcome o;
        o.kept = kept;
        o.cls.col = col;
        m.outcomes.push_back(o);
    };
    row(Col::control_stagger, 12.0f, true);
    row(Col::damage_health_fire, 40.0f, true);
    row(Col::damage_health_frost, 90.0f, false);   // not kept (a perk row): not the effect
    row(Col::self_harm_health, 99.0f, true);        // the cost to its user: never the effect
    CHECK(E::CostliestColumn(item, m) == Col::damage_health_fire);
    // A tie goes to the earlier row, as the game's strict > does.
    row(Col::damage_health_shock, 40.0f, true);
    CHECK(E::CostliestColumn(item, m) == Col::damage_health_fire);
    // No row with a cost (an old dump): unknown.
    for (auto& r : item.effects) r.cost = 0.0f;
    CHECK(E::CostliestColumn(item, m) == Col::_Count);
}

TEST_CASE("effect repeat key: rule 3 (no primary) -- the largest specific, a tie to the column first in effects.csv")
{
    // Ice Spike: frost damage with a small slow (a specific too).
    const auto spike = Cap({ { Col::damage, 0.75f }, { Col::control, 0.05f }, { Col::damage_health_frost, 0.75f },
        { Col::control_slow, 0.05f }, { Col::delivery_aimed, 1.0f }, { Col::hostile, 1.0f } });
    CHECK(ER::ClusterColumn(spike, Kind::Spell, Col::_Count) == Col::damage_health_frost);
    // A family or a modifier column never is the effect, however large.
    const auto onlyFamily = Cap({ { Col::damage, 1.0f }, { Col::delivery_aimed, 1.0f }, { Col::magicka_cost, 1.0f } });
    CHECK(ER::ClusterColumn(onlyFamily, Kind::Spell, Col::_Count) == Col::_Count);
    // A food with fortify_vital_health 1 and regen_health 1 (both specifics):
    // fortify_vital_health comes first in effects.csv; the input's order does not matter.
    const auto stew = Cap({ { Col::fortify_vital_health, 1.0f }, { Col::regen_health, 1.0f },
        { Col::restore_stamina, 0.93f }, { Col::kind_food, 1.0f } });
    CHECK(ER::ClusterColumn(stew, Kind::Food, Col::_Count) == Col::fortify_vital_health);
    const std::vector<E::Value> reversed(stew.rbegin(), stew.rend());
    CHECK(ER::ClusterColumn(reversed, Kind::Food, Col::_Count) == Col::fortify_vital_health);
    // A consumable's self harm is its cost, not its effect.
    const auto skooma = Cap({ { Col::restore_stamina, 0.4f }, { Col::self_harm_health, 0.9f }, { Col::kind_potion, 1.0f } });
    CHECK(ER::ClusterColumn(skooma, Kind::Potion, Col::_Count) == Col::restore_stamina);
}

TEST_CASE("effect repeat key: kinds are apart -- spell, scroll, staff, potion")
{
    const auto bolt = Bolt(Col::damage_health_frost, 0.6f);
    const auto spell = ER::KeyOf(bolt, Kind::Spell);
    const auto scroll = ER::KeyOf(bolt, Kind::Scroll);
    const auto staff = ER::KeyOf(bolt, Kind::Weapon);   // a staff: kind Weapon, no weapon_type_* column
    CHECK(spell != scroll);
    CHECK(spell != staff);
    CHECK(scroll != staff);
    CHECK(ER::ClusterColumn(bolt, Kind::Weapon, Col::damage_health_frost) == Col::damage_health_frost);
    const auto heal = Cap({ { Col::restore_health, 0.5f }, { Col::kind_potion, 1.0f } });
    CHECK(ER::KeyOf(heal, Kind::Potion) == kHealthPotion);
    CHECK(ER::KeyOf(heal, Kind::Food) != kHealthPotion);
}

TEST_CASE("effect repeat key: gear by its type, not its enchantment")
{
    const auto fireSword = Cap({ { Col::damage_health_fire, 0.27f }, { Col::weapon_type_sword, 1.0f },
        { Col::weapon_melee, 1.0f }, { Col::weapon_damage, 0.18f }, { Col::weapon_enchanted, 1.0f } });
    const auto magicSword = Cap({ { Col::damage_health_magic, 0.33f }, { Col::weapon_type_sword, 1.0f },
        { Col::weapon_melee, 1.0f }, { Col::weapon_damage, 0.55f }, { Col::weapon_enchanted, 1.0f } });
    const auto dagger = Cap({ { Col::weapon_type_dagger, 1.0f }, { Col::weapon_melee, 1.0f } });
    CHECK(ER::KeyOf(fireSword, Kind::Weapon) == ER::KeyOf(magicSword, Kind::Weapon));
    // The type wins over the primary effect (the enchantment's).
    CHECK(ER::ClusterColumn(fireSword, Kind::Weapon, Col::damage_health_fire) == Col::weapon_type_sword);
    CHECK(ER::KeyOf(dagger, Kind::Weapon) != ER::KeyOf(fireSword, Kind::Weapon));
    // Arrows and bolts; a ring and an amulet.
    const auto arrow = Cap({ { Col::ammo_arrow, 1.0f }, { Col::ammo_damage, 0.3f } });
    const auto bolt = Cap({ { Col::ammo_bolt, 1.0f }, { Col::ammo_damage, 0.3f } });
    CHECK(ER::KeyOf(arrow, Kind::Ammo) != ER::KeyOf(bolt, Kind::Ammo));
    const auto ring = Cap({ { Col::fortify_skill_destruction, 0.5f }, { Col::armour_slot_ring, 1.0f } });
    CHECK(ER::ClusterColumn(ring, Kind::Armour, Col::fortify_skill_destruction) == Col::armour_slot_ring);
}

TEST_CASE("effect repeat key: summons are exempt (pinned for later)")
{
    const auto atronach = Cap({ { Col::summon, 0.8f }, { Col::summon_creature_frost, 0.8f },
        { Col::delivery_target_location, 1.0f }, { Col::kind_spell, 1.0f } });
    const auto bound = Cap({ { Col::summon, 0.6f }, { Col::summon_bound_weapon, 0.6f }, { Col::kind_spell, 1.0f } });
    CHECK(ER::KeyOf(atronach, Kind::Spell) == ER::kExempt);
    CHECK(ER::KeyOf(bound, Kind::Spell) == ER::kExempt);
    CHECK(ER::Describe(ER::kExempt) == "exempt");
}

TEST_CASE("effect repeat key: cast at someone else is another key")
{
    const auto onSelf = Cap({ { Col::resist, 0.5f }, { Col::resist_fire, 0.5f }, { Col::delivery_self, 1.0f },
        { Col::kind_spell, 1.0f } });
    const auto onTarget = Cap({ { Col::resist, 0.5f }, { Col::resist_fire, 0.5f }, { Col::delivery_aimed, 1.0f },
        { Col::kind_spell, 1.0f } });
    const auto self = ER::KeyOf(onSelf, Kind::Spell);
    const auto other = ER::KeyOf(onTarget, Kind::Spell);
    CHECK(self != other);
    CHECK(ER::Describe(other) == "Spell resist_fire (at others)");
}

TEST_CASE("effect repeat key: an item with no effect is clustered by its kind")
{
    const auto gem = Cap({ { Col::kind_soulgem, 1.0f }, { Col::soulgem_capacity, 0.5f } });
    const auto gem2 = Cap({ { Col::kind_soulgem, 1.0f }, { Col::soulgem_capacity, 1.0f } });
    CHECK(ER::KeyOf(gem, Kind::SoulGem) == ER::KeyOf(gem2, Kind::SoulGem));
    CHECK(ER::KeyOf(gem, Kind::SoulGem) != ER::kExempt);
    CHECK(ER::Describe(ER::KeyOf(gem, Kind::SoulGem)) == "SoulGem -");
}

TEST_CASE("effect repeat term: free items pay nothing, each past them ln d more; off at d >= 1 or switched off")
{
    CHECK(ER::Term(0.5f, 1, 0) == 0.0);
    CHECK(ER::Term(0.5f, 1, 1) == doctest::Approx(std::log(0.5)));
    CHECK(ER::Term(0.5f, 1, 2) == doctest::Approx(2.0 * std::log(0.5)));
    CHECK(ER::Term(0.5f, 2, 1) == 0.0);
    CHECK(ER::Term(1.0f, 1, 5) == 0.0);
    // free 0 (a hand-built Input, a snapshot's EFF line) reads as 1: the best
    // of each effect is never discounted.
    CHECK(ER::Term(0.5f, 0, 0) == 0.0);
    CHECK(ER::Term(0.5f, 0, 1) == doctest::Approx(std::log(0.5)));
    CHECK(ER::EffectiveDiscount(false, 0.25f) == 1.0f);
    CHECK(ER::EffectiveDiscount(true, 0.25f) == 0.25f);
    CHECK(ER::EffectiveDiscount(true, 3.0f) == 1.0f);
    // 0 and below floor at x0.01 (finite: no -inf - -inf = NaN in a log line
    // or a comparison); NaN reads as off.
    CHECK(ER::EffectiveDiscount(true, 0.0f) == ER::kMinDiscount);
    CHECK(ER::EffectiveDiscount(true, -2.0f) == ER::kMinDiscount);
    CHECK(ER::EffectiveDiscount(true, std::numeric_limits<float>::quiet_NaN()) == 1.0f);
    CHECK(std::isfinite(ER::Term(ER::EffectiveDiscount(true, 0.0f), 1, 3)));
}

// -----------------------------------------------------------------------------
// The allocation
// -----------------------------------------------------------------------------

TEST_CASE("effect repeat fill: the best of each effect before a second frost spell")
{
    // Frost 3.0 and 2.9, fire 2.5, shock 2.3: by rank the page would be
    // frost, frost, fire. With x0.5 the second frost competes at 2.9 - 0.69 =
    // 2.21: fire and shock go first.
    auto in = Page(3, { Cand(1, 3.0, kFrost), Cand(2, 2.9, kFrost), Cand(3, 2.5, kFire), Cand(4, 2.3, kShock) });
    const auto out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 4 });
    // Keys 2 and 3 took fire and shock because of the discount (the class cap
    // alone would have put the frost twin on each); the twin is noted once.
    CHECK_FALSE(out.slots[0].byEffect);
    CHECK(out.slots[1].byEffect);
    CHECK(out.slots[2].byEffect);
    CHECK(out.effectSkipped == std::vector<std::uint32_t>{ 1 });

    // A twin far enough ahead still takes a key: 2.9 - 0.69 = 2.21 beats a shock at 2.0.
    in.candidates[3].score = 2.0;
    CHECK(Shown(in, Allocate(in)) == std::vector<std::uint32_t>{ 1, 3, 2 });

    // Off: the ranking's page.
    in.candidates[3].score = 2.3;
    in.settings.effectRepeat = false;
    const auto off = Allocate(in);
    CHECK(Shown(in, off) == std::vector<std::uint32_t>{ 1, 2, 3 });
    CHECK(off.effectSkipped.empty());
    in.settings.effectRepeat = true;
    in.settings.effectDiscount = 1.0f;
    CHECK(Shown(in, Allocate(in)) == std::vector<std::uint32_t>{ 1, 2, 3 });
}

TEST_CASE("effect repeat fill: iEffectFreeSlots = 2 keeps two of an effect at full score")
{
    auto in = Page(3, { Cand(1, 3.0, kFrost), Cand(2, 2.9, kFrost), Cand(3, 2.8, kFrost), Cand(4, 2.3, kShock) });
    in.settings.effectFree = 2;
    CHECK(Shown(in, Allocate(in)) == std::vector<std::uint32_t>{ 1, 2, 4 });
}

TEST_CASE("effect repeat fill: summons and exempt rows are never discounted")
{
    // Two summons (key 0) and a fire spell: both summons keep their rank.
    auto in = Page(2, { Cand(1, 3.0, ER::kExempt), Cand(2, 2.9, ER::kExempt), Cand(3, 2.5, kFire) });
    const auto out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 2 });
    CHECK(out.effectSkipped.empty());
}

TEST_CASE("effect repeat fill: a key with a job is not discounted, but what it shows counts")
{
    // Key 0 is a job key (class 5) that only frost spell 2 matches; key 1 is
    // Regular. The job key shows its frost spell at full score, and it is on
    // the page first: frost spell 1 is the second of its effect there, even
    // ranked above it (3.0 - 0.69 = 2.31 < the fire spell's 2.5).
    auto in = Page(2, { Cand(1, 3.0, kFrost), Cand(2, 2.9, kFrost, 1u << 5), Cand(3, 2.5, kFire) });
    in.slots[0] = Job(5, 1);
    CHECK(Shown(in, Allocate(in)) == std::vector<std::uint32_t>{ 2, 3 });
    // A frost spell well ahead still takes the Regular key (3.4 - 0.69 > 2.5).
    in.candidates[0].score = 3.4;
    CHECK(Shown(in, Allocate(in)) == std::vector<std::uint32_t>{ 2, 1 });
}

TEST_CASE("effect repeat hold: a held second frost spell holds at its discounted score")
{
    // Seated: frost 1 on key 0, frost 2 on key 1, fire 3 on key 2. Shock 4
    // waits off the page. Without beliefs the line is ln 1.5 = 0.405.
    auto in = Page(3, { Cand(1, 3.0, kFrost), Cand(2, 2.9, kFrost), Cand(3, 2.5, kFire), Cand(4, 2.5, kShock) });
    Seat(in, { 1, 2, 3 });
    // The second frost holds at 2.9 - 0.693 = 2.207; shock at 2.5 is 0.29
    // over it, under the line: no change.
    auto out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 2, 3 });
    CHECK(GaveWay(out) == nullptr);
    // The page is stable from run to run.
    for (int run = 0; run < 3; ++run) {
        in.memory = out.memory;
        out = Allocate(in);
        CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 2, 3 });
    }

    // Shock at 2.7 clears the line against the discounted score (0.49 >
    // 0.405) though not against the full one (2.7 < 2.9): it takes the
    // second frost's key, and the discount decided it.
    in.candidates[3].score = 2.7;
    in.memory = SA::PageMemory{};
    Seat(in, { 1, 2, 3 });
    out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 4, 3 });
    const auto* e = GaveWay(out);
    REQUIRE(e != nullptr);
    CHECK(e->a == 1u);
    CHECK(e->byEffect);
    CHECK(e->ez == doctest::Approx(std::log(0.5)));
    CHECK(e->ew == 0.0);
    CHECK(out.slots[1].byEffect);

    // ...once: the frost twin cannot take the key back by the same rule, it
    // would compete at its discounted score. Several runs, nothing moves.
    for (int run = 0; run < 3; ++run) {
        in.memory = out.memory;
        out = Allocate(in);
        CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 4, 3 });
        CHECK(GaveWay(out) == nullptr);
    }
}

TEST_CASE("effect repeat hold: a better twin arriving is the one discounted, and takes the second twin's key")
{
    // Frost 1 (3.0) and frost 2 (2.9) are held, frost 1 the incumbent (it
    // holds its seat and stands first in its cluster); frost 5 (3.5) is off
    // the page. Against frost 1 it competes as the second of its cluster
    // (3.5 - 0.69 = 2.81 < 3.0: no change, the full score stays with the
    // incumbent); against frost 2, itself discounted (2.21), it clears the
    // line (0.6 > 0.405) and takes its key. The page shows the best frost
    // spell either way.
    auto in = Page(3, { Cand(5, 3.5, kFrost), Cand(1, 3.0, kFrost), Cand(2, 2.9, kFrost), Cand(3, 2.5, kFire) });
    Seat(in, { 1, 2, 3 });
    in.memory.effectRank[1] = 1;   // frost 2 stood second
    auto out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 5, 3 });
    const auto* e = GaveWay(out);
    REQUIRE(e != nullptr);
    CHECK(e->a == 1u);
    CHECK(e->ez == doctest::Approx(std::log(0.5)));
    CHECK(e->ew == doctest::Approx(std::log(0.5)));
    // Recorded: frost 1 first, frost 5 second, the fire spell first of its own.
    CHECK(out.memory.effectRank[0] == 0u);
    CHECK(out.memory.effectRank[1] == 1u);
    CHECK(out.memory.effectRank[2] == 0u);
    // ...and it holds.
    for (int run = 0; run < 3; ++run) {
        in.memory = out.memory;
        out = Allocate(in);
        CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 5, 3 });
        CHECK(GaveWay(out) == nullptr);
    }
}

TEST_CASE("effect repeat hold: the full score stays with the incumbent when its twin's score moves past it")
{
    // The review's sequence A (2026-12-06): F1 5.00 and F2 4.95, frost twins,
    // X 4.25 a fire spell; two keys; the fixed margin at 0 (any lead takes
    // the key, the challenger rule at tau = 0.5). F2 holds at 4.257 against
    // X. F1 dips to 4.90 while F2 rises to 5.05: read by score, F1 became the
    // second frost spell (4.207 < X) and X took its key, then gave it back
    // when the scores returned -- two changes where without the discount
    // there are none. F1 holds its seat and stays first of its cluster.
    auto in = Page(2, { Cand(1, 5.00, kFrost), Cand(2, 4.95, kFrost), Cand(3, 4.25, kFire) });
    in.settings.challengerMargin = 0.0f;
    auto out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 2 });
    in.memory = out.memory;
    out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 2 });
    CHECK(out.memory.effectRank[0] == 0u);
    CHECK(out.memory.effectRank[1] == 1u);
    const double scores[][2] = { { 4.90, 5.05 }, { 5.00, 4.95 }, { 4.80, 5.20 }, { 5.00, 4.95 } };
    for (const auto& sc : scores) {
        in.memory = out.memory;
        in.candidates[0].score = sc[0];
        in.candidates[1].score = sc[1];
        out = Allocate(in);
        CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 2 });
        CHECK(GaveWay(out) == nullptr);
        CHECK(out.memory.effectRank[1] == 1u);
    }
    // F1 really falling behind X gives way, as it would without the discount
    // (it is held at its full score: 4.20 < 4.25).
    in.memory = out.memory;
    in.candidates[0].score = 4.20;
    out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 3, 2 });
    const auto* e = GaveWay(out);
    REQUIRE(e != nullptr);
    CHECK_FALSE(e->byEffect);
    // F2 is now first of its cluster: recorded so.
    CHECK(out.memory.effectRank[1] == 0u);
}

TEST_CASE("effect repeat hold: an override marking the incumbent in place does not free its twin")
{
    // F1 (5.0) holds key 0, X (4.5) key 1, Y (4.4) key 2; F1's twin F2 (4.9)
    // waits off the page at 4.21. An override of F1 (ammo, a soul gem: the
    // quiet prompts mark in place) turns key 0 into an override key. Counted
    // as ranked rows only, F1 dropped out of its cluster's count, F2 jumped
    // to its full 4.9 and took Y's key (0.5 > 0.405), and gave it back when
    // the override ended. F1 still holds its seat: it still counts.
    auto in = Page(3, { Cand(1, 5.0, kFrost), Cand(2, 4.9, kFrost), Cand(3, 4.5, kFire), Cand(4, 4.4, kShock) });
    Seat(in, { 1, 3, 4 });
    auto out = Allocate(in);
    REQUIRE(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 4 });

    SA::OverrideRec o;
    o.formID = 1;
    o.dedupKey = 1;
    o.name = "C1";
    o.category = 4;
    o.pinnedToSlot = false;
    o.matchMask = 1u << kRegular;
    for (int run = 0; run < 3; ++run) {
        in.memory = out.memory;
        in.overridesActive = true;
        in.overrides = { o };
        out = Allocate(in);
        CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 4 });
        CHECK(out.slots[0].kind == SA::Kind::Override);
        CHECK(GaveWay(out) == nullptr);
    }
    in.memory = out.memory;
    in.overridesActive = false;
    in.overrides.clear();
    out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 4 });
    CHECK(out.slots[0].kind == SA::Kind::Normal);
    CHECK(GaveWay(out) == nullptr);
}

TEST_CASE("effect repeat hold: a Remembrance hold of the incumbent does not free its twin")
{
    // The same page; the player pressed key 0, and a Remembrance hold shows
    // F1 there for 15 s (pinned, placed by a rule). F1 still holds its seat,
    // so it still counts: F2 stays discounted, nothing moves, on the way in
    // or out.
    auto in = Page(3, { Cand(1, 5.0, kFrost), Cand(2, 4.9, kFrost), Cand(3, 4.5, kFire), Cand(4, 4.4, kShock) });
    Seat(in, { 1, 3, 4 });
    auto out = Allocate(in);
    REQUIRE(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 4 });
    for (int run = 0; run < 3; ++run) {
        in.memory = out.memory;
        in.holds[0] = { true, 1u };
        out = Allocate(in);
        CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 4 });
        CHECK(out.slots[0].kind == SA::Kind::Remembered);
        CHECK(GaveWay(out) == nullptr);
    }
    in.memory = out.memory;
    in.holds[0] = {};
    out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 4 });
    CHECK(GaveWay(out) == nullptr);
}

TEST_CASE("effect repeat wildcard: a twin kept off the page is drawn at its discounted relevance")
{
    // Three Regular keys, the last the wildcard's seat. Frost 1 is shown;
    // frost 2 (just under frost 1) is the best row not shown. On raw scores
    // it led the draw (rel = logistic(2.95 - 2.5) = 0.61) and raised the
    // chance of a roll; weighed as the page weighs it, it competes at
    // 2.95 - 0.69 = 2.26, under the cut (rel 0.44), and the shock spell
    // (2.45, rel 0.49) leads.
    auto in = Page(3, { Cand(1, 3.0, kFrost), Cand(2, 2.95, kFrost), Cand(3, 2.9, kFire), Cand(4, 2.6, kFire),
        Cand(5, 2.45, kShock), Cand(6, 2.5, kShock) });
    std::stable_sort(in.candidates.begin(), in.candidates.end(),
        [](const SA::CandidateRec& a, const SA::CandidateRec& b) { return a.score > b.score; });
    for (auto& s : in.slots) s.wildcardsEnabled = true;
    for (auto& c : in.candidates) c.sd = 1.0;
    in.wildcard.roll = true;
    in.wildcard.uRoll = 0.0;   // roll
    in.wildcard.uDraw = 0.0;   // the first row of the distribution, read below
    // The page before the draw: frost 1, fire 3, shock 6 on the seat (the
    // second frost and the second fire kept off by the discount). Shock 6
    // leaves the seat, so the cut is its 2.5, and shock 5 has no twin left
    // on the page: the draw weighs frost 2 at 2.26, fire 4 at 1.91, shock 5
    // at 2.45 -- shock 5 leads.
    const auto out = Allocate(in);
    REQUIRE(out.wildcard.rolled);
    CHECK(out.wildcard.pool == 3u);
    namespace WP = Huginn::Core::Wildcard;
    CHECK(out.wildcard.topWeight == doctest::Approx(WP::Weight(WP::Relevance(2.45, 2.5), 1.0)));
    // Off: the page by rank (frost 1, frost 2, fire 3) and the draw on raw
    // scores; fire 4 at 2.6 over a cut of 2.9.
    in.settings.effectRepeat = false;
    const auto off = Allocate(in);
    REQUIRE(off.wildcard.rolled);
    CHECK(off.wildcard.topWeight == doctest::Approx(WP::Weight(WP::Relevance(2.6, 2.9), 1.0)));
    // The discount on, but the draw on raw scores (the 0.24.61 draft): frost
    // 2 would lead at rel logistic(0.45) = 0.61, above any row tied with the cut.
    CHECK(WP::Relevance(2.95, 2.5) > 0.6);
    CHECK(WP::Relevance(2.95 + std::log(0.5), 2.5) < 0.5);
}

TEST_CASE("effect repeat hold: a newly freed key takes the best of a new effect")
{
    // Frost 1 and fire 3 are seated; key 2's owner left the page. The freed
    // key takes shock 4 (2.3) over frost 2 (2.9 - 0.69 = 2.21).
    auto in = Page(3, { Cand(1, 3.0, kFrost), Cand(2, 2.9, kFrost), Cand(3, 2.5, kFire), Cand(4, 2.3, kShock) });
    Seat(in, { 1, 3, 99 });
    const auto out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 4 });
    CHECK(out.slots[2].byEffect);
    CHECK(out.effectSkipped == std::vector<std::uint32_t>{ 1 });
}

TEST_CASE("effect repeat: an override is not discounted and does not count")
{
    // An urgent health potion (override, form 9) pinned to key 0. Health
    // potion 1 is the best ranked row: it is not a repeat of the override's
    // potion, and keeps key 1 at full score; health potion 2 is its repeat.
    auto in = Page(3, { Cand(1, 3.0, kHealthPotion), Cand(2, 2.9, kHealthPotion), Cand(3, 2.5, kFire) });
    in.slots[0].overrideAccept = 1u << 0;   // HP
    in.overridesActive = true;
    SA::OverrideRec o;
    o.formID = 9;
    o.dedupKey = 9;
    o.name = "Urgent";
    o.category = 0;
    o.pinnedToSlot = true;
    o.matchMask = 1u << kRegular;
    in.overrides.push_back(o);
    const auto out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 9, 1, 3 });
    CHECK(out.slots[0].kind == SA::Kind::Override);
    CHECK_FALSE(out.slots[1].byEffect);
}

TEST_CASE("effect repeat: the wildcard is not discounted and does not count")
{
    // Three keys, the last the wildcard's seat. The cached wildcard is a frost
    // spell scoring ABOVE the ranked frost spell: counted, it would push it
    // to its discounted score (3.0 - 0.69 < 2.9) and off the page.
    auto in = Page(3, { Cand(7, 3.5, kFrost), Cand(1, 3.0, kFrost), Cand(4, 2.9, kShock), Cand(3, 2.8, kFire) });
    for (auto& s : in.slots) s.wildcardsEnabled = true;
    in.wildcard.pinned = 0;   // row 0, form 7
    const auto out = Allocate(in);
    const auto page = SA::PageOf(in, out);
    CHECK(out.wildcard.seat == 2u);
    CHECK(page[2].kind == SA::Kind::Wildcard);
    CHECK(page[2].formID == 7u);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 4, 7 });
    CHECK(out.effectSkipped.empty());
}

TEST_CASE("effect repeat: the memoryless page (the combat upsert's challengers) applies it too")
{
    // The live page holds the second frost (under the line); the page the
    // ranking alone builds does not show it.
    auto in = Page(3, { Cand(1, 3.0, kFrost), Cand(2, 2.9, kFrost), Cand(3, 2.5, kFire), Cand(4, 2.5, kShock) });
    Seat(in, { 1, 2, 3 });
    CHECK(Shown(in, Allocate(in)) == std::vector<std::uint32_t>{ 1, 2, 3 });
    SA::Input bare = in;
    std::vector<double> scores;
    for (const auto& c : bare.candidates) scores.push_back(c.score);
    std::vector<std::uint32_t> order;
    SA::MakeStateless(bare, scores, order);
    CHECK(bare.candidates[1].effectKey == kFrost);
    CHECK(Shown(bare, Allocate(bare)) == std::vector<std::uint32_t>{ 1, 3, 4 });
}

TEST_CASE("effect repeat: the legacy arithmetic has none, and pages without keys are unchanged")
{
    // The golden tests' legacy policy carries no effect discount; on a page
    // with no cluster keys the game's policy gives the same page.
    auto in = Page(3, { Cand(1, 3.0, 0), Cand(2, 2.9, 0), Cand(3, 2.5, 0), Cand(4, 2.3, 0) });
    const auto fresh = Allocate(in);
    const auto legacy = Allocate(in, LegacySlotPolicy::From(in.settings));
    CHECK(DiffOutputs(in, legacy, fresh).empty());
    CHECK(Shown(in, fresh) == std::vector<std::uint32_t>{ 1, 2, 3 });
}

TEST_CASE("effect repeat: a snapshot carries the keys and the settings")
{
    auto in = Page(3, { Cand(1, 3.0, kFrost), Cand(2, 2.9, kFrost), Cand(3, 2.5, kFire) });
    in.settings.effectDiscount = 0.25f;
    in.settings.effectFree = 2;
    SA::Snapshot snap;
    snap.tag = "eff";
    snap.in = in;
    const std::string text = SA::WriteSnapshot(snap, nullptr);
    CHECK(text.find("EFF 1 0.25 2\n") != std::string::npos);
    std::vector<SA::Snapshot> back;
    std::string err;
    REQUIRE(SA::ReadSnapshots(text, back, &err));
    REQUIRE(back.size() == 1);
    CHECK(back[0].in.settings.effectDiscount == 0.25f);
    CHECK(back[0].in.settings.effectFree == 2u);
    CHECK(back[0].in.candidates[1].effectKey == kFrost);
    CHECK(back[0].in.candidates[2].effectKey == kFire);
    CHECK(SA::WriteSnapshot(back[0], nullptr) == text);

    // The seated order (PageMemory::effectRank) rides on the MEM line.
    snap.in.memory.effectRank[1] = 1;
    snap.in.memory.effectRank[2] = 3;
    const std::string ranked = SA::WriteSnapshot(snap, nullptr);
    back.clear();
    REQUIRE(SA::ReadSnapshots(ranked, back, &err));
    REQUIRE(back.size() == 1);
    CHECK(back[0].in.memory.effectRank == snap.in.memory.effectRank);
    CHECK(SA::WriteSnapshot(back[0], nullptr) == ranked);
    snap.in.memory.effectRank = {};

    // No keys: no EFF line (the recorded fixtures stay as written).
    for (auto& c : in.candidates) c.effectKey = 0;
    snap.in = in;
    CHECK(SA::WriteSnapshot(snap, nullptr).find("EFF") == std::string::npos);
}
