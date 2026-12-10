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

TEST_CASE("effect repeat fill: a key with a job is not discounted")
{
    // Key 0 is a job key (class 5) that only frost spell 2 matches; key 1 is
    // Regular. Frost 2 is the second of its cluster (2.9 < 3.0), but a key
    // with a job weighs it at full score and shows it; the Regular key shows
    // the leader, frost 1, at full score too.
    auto in = Page(2, { Cand(1, 3.0, kFrost), Cand(2, 2.9, kFrost, 1u << 5), Cand(3, 2.5, kFire) });
    in.slots[0] = Job(5, 1);
    auto out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 2, 1 });
    CHECK(out.effectRank == std::vector<std::uint32_t>{ 0, 1, 0 });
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

TEST_CASE("effect repeat order: a better twin within the line stands behind the leader")
{
    // Frost 1 (3.0) leads its cluster, frost 2 (2.9) is second; then frost 5
    // arrives at 3.3: 0.3 over the leader and 0.4 over frost 2, under the
    // hold's margin ln 1.5 = 0.405 both times. It joins at the back (third:
    // 3.3 - 2 ln 2 = 1.91) and nothing on the page moves -- as the plain hold
    // would not let it take frost 1's key.
    auto in = Page(3, { Cand(1, 3.0, kFrost), Cand(2, 2.9, kFrost), Cand(3, 2.5, kFire) });
    auto out = Allocate(in);
    REQUIRE(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 2 });
    REQUIRE(out.memory.effectOrder.size() == 3u);
    in.memory = out.memory;
    in.candidates.insert(in.candidates.begin(), Cand(5, 3.3, kFrost));
    out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 2 });
    CHECK(GaveWay(out) == nullptr);
    CHECK(out.effectRank == std::vector<std::uint32_t>{ 2, 0, 1, 0 });
    for (int run = 0; run < 3; ++run) {
        in.memory = out.memory;
        out = Allocate(in);
        CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 2 });
        CHECK(out.effectRank == std::vector<std::uint32_t>{ 2, 0, 1, 0 });
    }
}

TEST_CASE("effect repeat order: a twin clearing the line takes the lead")
{
    // The same page with frost 5 at 3.5: 0.5 over the leader, past the
    // margin. It leads; frost 1 and frost 2 are now the second and third of
    // the cluster (2.31, 1.51). The hold weighs that: frost 5 takes frost 1's
    // key, and shock 4 (2.4) takes frost 2's.
    auto in = Page(3, { Cand(1, 3.0, kFrost), Cand(2, 2.9, kFrost), Cand(3, 2.5, kFire), Cand(4, 2.4, kShock) });
    Seat(in, { 1, 2, 3 });
    auto out = Allocate(in);
    REQUIRE(Shown(in, out) == std::vector<std::uint32_t>{ 1, 2, 3 });
    in.memory = out.memory;
    in.candidates.insert(in.candidates.begin(), Cand(5, 3.5, kFrost));
    out = Allocate(in);
    CHECK(out.effectRank == std::vector<std::uint32_t>{ 0, 1, 2, 0, 0 });
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 5, 4, 3 });
    for (int run = 0; run < 3; ++run) {
        in.memory = out.memory;
        out = Allocate(in);
        CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 5, 4, 3 });
        CHECK(GaveWay(out) == nullptr);
    }
}

TEST_CASE("effect repeat order: the lead stays put while a twin's score wobbles past it")
{
    // The first review's sequence A, at the default margin: F1 5.00 and F2
    // 4.95, frost twins; X 4.25 a fire spell; two keys. F2 holds at 4.257
    // against X. Read off the scores, F2 rising past F1 made F1 the second
    // frost spell (4.207 < X), X took its key and gave it back when the
    // scores returned. The lead changes hands only past the hold's margin
    // (0.405): through these moves F1 leads and nothing moves.
    auto in = Page(2, { Cand(1, 5.00, kFrost), Cand(2, 4.95, kFrost), Cand(3, 4.25, kFire) });
    auto out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 2 });
    const double scores[][2] = { { 4.90, 5.05 }, { 5.00, 4.95 }, { 4.80, 5.20 }, { 5.00, 4.95 } };
    for (const auto& sc : scores) {
        in.memory = out.memory;
        in.candidates[0].score = sc[0];
        in.candidates[1].score = sc[1];
        out = Allocate(in);
        CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 2 });
        CHECK(GaveWay(out) == nullptr);
        CHECK(out.effectRank[0] == 0u);
        CHECK(out.effectRank[1] == 1u);
    }
    // F2 clearing the margin (5.45 - 5.00 = 0.45) takes the lead: F1 is now
    // the second (5.00 - 0.69 = 4.31), still over X, and holds its key.
    in.memory = out.memory;
    in.candidates[1].score = 5.45;
    out = Allocate(in);
    CHECK(out.effectRank[0] == 1u);
    CHECK(out.effectRank[1] == 0u);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 2 });
    // F1 really falling behind X gives way, as it would without the
    // discount on the scores the run weighs (4.20 - 0.69 < 4.25).
    in.memory = out.memory;
    in.candidates[0].score = 4.20;
    out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 3, 2 });
    REQUIRE(GaveWay(out) != nullptr);
}

TEST_CASE("effect repeat order: the leader keeps its full score through a pinned override on its key (review 2, case 1)")
{
    // The second review's case 1. Keys 0-2, an HP override pinned to key 0
    // ([Overrides] bPinHealthToSlot, the default). D (frost 5.0) leads its
    // cluster on key 0, F2 (frost 4.7) holds key 1 at 4.007, Y (shock 4.5)
    // key 2; X (fire 4.38) waits off the page (0.37 over F2's 4.007, under
    // the line). With the lead read off the page, the override took D off
    // it, F2 became first of its cluster and kept it, and D came back
    // discounted (4.31) and lost key 0 to X (4.38) for good: X, F2, Y. The
    // lead is the page's memory, not what it shows: D leads throughout. With
    // the override up, D at full score takes F2's key (5.0 over 4.007); when
    // it ends D goes home to key 0 and X fills the key it leaves (4.38 over
    // F2's 4.007): D, X, Y -- the best of each effect -- and it stays.
    auto in = Page(3, { Cand(1, 5.0, kFrost), Cand(2, 4.7, kFrost), Cand(4, 4.5, kShock), Cand(3, 4.38, kFire) });
    in.slots[0].overrideAccept = 1u << 0;   // HP
    Seat(in, { 1, 2, 4 });
    auto out = Allocate(in);
    REQUIRE(Shown(in, out) == std::vector<std::uint32_t>{ 1, 2, 4 });

    SA::OverrideRec o;
    o.formID = 9;
    o.dedupKey = 9;
    o.name = "Urgent";
    o.category = 0;
    o.pinnedToSlot = true;
    o.matchMask = 1u << kRegular;
    for (int run = 0; run < 4; ++run) {
        in.memory = out.memory;
        in.nowNs += 300'000'000LL;
        in.overridesActive = true;
        in.overrides = { o };
        out = Allocate(in);
        CHECK(out.slots[0].kind == SA::Kind::Override);
        if (run > 0) CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 9, 1, 4 });
        CHECK(out.effectRank[0] == 0u);   // D leads
        CHECK(out.effectRank[1] == 1u);
    }
    in.memory = out.memory;
    in.nowNs += 300'000'000LL;
    in.overridesActive = false;
    in.overrides.clear();
    out = Allocate(in);
    CHECK(out.effectRank[0] == 0u);
    const auto page = Shown(in, out);
    CHECK(page == std::vector<std::uint32_t>{ 1, 3, 4 });   // D back on its key at full score
    for (int run = 0; run < 3; ++run) {
        in.memory = out.memory;
        in.nowNs += 300'000'000LL;
        const auto again = Allocate(in);
        CHECK(Shown(in, again) == page);
        out = again;
    }
}

TEST_CASE("effect repeat order: a holder is not discounted for a twin that gives way later in the pass (review 2, case 2)")
{
    // The second review's case 2. Key A (key 0) is judged before key B (key
    // 1). t2 (frost 5.0) leads its cluster on key B, t1 (frost 4.8) holds
    // key A at 4.107; X (fire 4.55) waits, and Y (shock) rises to 5.5. The
    // terms were read off the page as the hold went: t1 was weighed as
    // second while t2 was still held, X took key A (0.443 > 0.405), then Y
    // took key B from t2, and next run t2 came back at full score over X and
    // swapped home: A t1 -> X -> Y, B t2 -> Y -> t2. Decided once, before
    // the hold: Y takes key A from t1 (the best challenger, 5.5 over 4.107),
    // t2 holds key B against X (4.55 < 5.0), and that is the page: one key
    // changes, as under the plain hold.
    auto in = Page(2, { Cand(2, 5.0, kFrost), Cand(1, 4.8, kFrost), Cand(3, 4.55, kFire), Cand(4, 3.0, kShock) });
    Seat(in, { 1, 2 });
    in.memory.effectOrder = { { 2, kFrost, in.nowNs }, { 1, kFrost, in.nowNs } };
    in.candidates[3].score = 5.5;
    std::stable_sort(in.candidates.begin(), in.candidates.end(),
        [](const SA::CandidateRec& a, const SA::CandidateRec& b) { return a.score > b.score; });
    auto out = Allocate(in);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 4, 2 });
    int gives = 0;
    for (const auto& e : out.events) gives += e.kind == SA::EventKind::HoldGaveWay ? 1 : 0;
    CHECK(gives == 1);
    for (int run = 0; run < 3; ++run) {
        in.memory = out.memory;
        in.nowNs += 300'000'000LL;
        out = Allocate(in);
        CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 4, 2 });
        CHECK(GaveWay(out) == nullptr);
    }
    // The plain hold makes the same one change.
    in.memory = SA::PageMemory{};
    Seat(in, { 1, 2 });
    in.settings.effectRepeat = false;
    CHECK(Shown(in, Allocate(in)) == std::vector<std::uint32_t>{ 4, 2 });
}

TEST_CASE("effect repeat order: the lead goes to a twin that beats the leader by the margin, past near-tied rows (review 3)")
{
    // The third review's case: frost A 3.00, B 3.35, C 3.70, remembered in
    // that order (learned one by one, each within the margin of the one
    // before). A row that could pass only its neighbour stayed there: C, the
    // best, the most discounted (2.31), and A shown at full score. A tier is
    // won against its WEAKEST row by the best row below: C beats A by 0.70,
    // takes the lead and A's key; A steps down to second, B (0.35 over A,
    // within the margin) stays third.
    const std::uint32_t kA = 1, kB = 2, kC = 3;
    auto in = Page(3, { Cand(kC, 3.70, kFrost), Cand(kB, 3.35, kFrost), Cand(kA, 3.00, kFrost), Cand(4, 2.6, kFire),
        Cand(5, 2.5, kShock) });
    Seat(in, { kA, 4, 5 });
    in.memory.effectOrder = { { kA, kFrost, in.nowNs }, { kB, kFrost, in.nowNs }, { kC, kFrost, in.nowNs } };
    auto out = Allocate(in);
    CHECK(out.effectRank == std::vector<std::uint32_t>{ 0, 2, 1, 0, 0 });
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ kC, 4, 5 });
    for (int run = 0; run < 3; ++run) {
        in.memory = out.memory;
        out = Allocate(in);
        CHECK(Shown(in, out) == std::vector<std::uint32_t>{ kC, 4, 5 });
        CHECK(out.effectRank == std::vector<std::uint32_t>{ 0, 2, 1, 0, 0 });
    }
}

TEST_CASE("effect repeat order: twins learned one by one -- the leader trails the best by at most the margin")
{
    // A mage's progression: frost spells learned one at a time, each 0.3
    // over the last (within the margin of it). Every run the leader is at
    // most 0.405 under the cluster's best; a late joiner well over the
    // leader takes the lead at once, whatever stands between.
    auto in = Page(3, { Cand(1, 3.0, kFrost), Cand(8, 2.0, kFire), Cand(9, 1.9, kShock) });
    auto out = Allocate(in);
    const auto learn = [&in](std::uint32_t id, double sc) {
        in.candidates.push_back(Cand(id, sc, kFrost));
        std::stable_sort(in.candidates.begin(), in.candidates.end(),
            [](const SA::CandidateRec& a, const SA::CandidateRec& b) { return a.score > b.score; });
    };
    const auto rankOf = [&in](const SA::Output& o, std::uint32_t id) {
        for (std::size_t i = 0; i < in.candidates.size(); ++i) {
            if (in.candidates[i].formID == id) return o.effectRank[i];
        }
        return SA::kNone;
    };
    const double scores[] = { 3.3, 3.6, 3.9, 4.2 };
    std::uint32_t id = 2;
    for (const double sc : scores) {
        in.memory = out.memory;
        in.nowNs += 1'000'000'000LL;
        learn(id++, sc);
        out = Allocate(in);
        double leader = 0.0, best = 0.0;
        for (std::size_t i = 0; i < in.candidates.size(); ++i) {
            if (in.candidates[i].effectKey != kFrost) continue;
            best = std::max(best, in.candidates[i].score);
            if (out.effectRank[i] == 0) leader = in.candidates[i].score;
        }
        CHECK(best - leader <= std::log(1.5) + 1e-9);
    }
    // 3.0, 3.3, 3.6 (beats 3.0 by 0.6: leads), 3.9 (0.3 over it: behind),
    // 4.2 (0.6 over 3.6: leads).
    CHECK(rankOf(out, 5) == 0u);
    CHECK(rankOf(out, 3) == 1u);
    // A spell learned late, 1.0 over the leader: leads on its first run.
    in.memory = out.memory;
    learn(20, 5.2);
    out = Allocate(in);
    CHECK(rankOf(out, 20) == 0u);
    const auto page = Shown(in, out);
    CHECK(std::find(page.begin(), page.end(), 20u) != page.end());
}

TEST_CASE("effect repeat order: an emptied order starts from the page's seats (a page switch round trip)")
{
    // D (frost 5.0) leads on key 0; X (fire 4.8) and Y (shock 4.6) on the
    // others; twin F2 rises to 5.3, within the margin of D: D keeps the
    // lead and F2 waits at 4.61. A page switch empties the order (every
    // page's) and keeps the seats: rebuilt by score F2 led, D dropped to
    // 4.31 and gave its key to F2 (0.99 over it) where the plain hold moves
    // nothing. Rows new to the order that a key holds as its seat come
    // first: D leads again and nothing moves.
    auto in = Page(3, { Cand(1, 5.0, kFrost), Cand(3, 4.8, kFire), Cand(4, 4.6, kShock), Cand(2, 4.5, kFrost) });
    auto out = Allocate(in);
    REQUIRE(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 4 });
    in.memory = out.memory;
    in.candidates[3].score = 5.3;
    std::stable_sort(in.candidates.begin(), in.candidates.end(),
        [](const SA::CandidateRec& a, const SA::CandidateRec& b) { return a.score > b.score; });
    REQUIRE(in.candidates[0].formID == 2u);   // F2 first, then D
    out = Allocate(in);
    REQUIRE(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 4 });
    REQUIRE(out.effectRank[1] == 0u);
    // The switch away and back.
    in.memory = out.memory;
    in.memory.effectOrder.clear();
    out = Allocate(in);
    CHECK(out.effectRank[1] == 0u);   // D
    CHECK(out.effectRank[0] == 1u);   // F2
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 4 });
    CHECK(GaveWay(out) == nullptr);
    // No seats either (a game load): by score, F2 leads.
    in.memory = SA::PageMemory{};
    out = Allocate(in);
    CHECK(out.effectRank[0] == 0u);
}

TEST_CASE("effect repeat: the memoryless page (the combat upsert's) keeps the live page's leader -- two swords")
{
    // Gear has no one-answer rule in the combat upsert: a sword the
    // memoryless page wants and no key shows is a challenger for a frozen
    // key. Sword D (5.0) leads on the live page; sword F2 (5.3, within the
    // margin) waits discounted. Ranked by score alone, the memoryless page
    // made F2 the leader and asked for it -- a second sword. Handed the live
    // run's order, it shows D and discounts F2, as the live page does.
    const std::uint32_t kSword = ER::PackKey(Kind::Weapon, Col::weapon_type_sword, false);
    auto in = Page(3, { Cand(1, 5.0, kSword), Cand(3, 4.8, kFire), Cand(4, 4.7, kShock), Cand(2, 4.5, kSword) });
    auto out = Allocate(in);
    in.memory = out.memory;
    in.candidates[3].score = 5.3;
    std::stable_sort(in.candidates.begin(), in.candidates.end(),
        [](const SA::CandidateRec& a, const SA::CandidateRec& b) { return a.score > b.score; });
    out = Allocate(in);
    REQUIRE(Shown(in, out) == std::vector<std::uint32_t>{ 1, 3, 4 });

    auto stateless = [&](bool withOrder) {
        SA::Input bare = in;
        if (withOrder) bare.memory.effectOrder = out.memory.effectOrder;
        std::vector<double> scores;
        for (const auto& c : bare.candidates) scores.push_back(c.score);
        std::vector<std::uint32_t> order;
        SA::MakeStateless(bare, scores, order);
        if (!withOrder) bare.memory.effectOrder.clear();
        return Shown(bare, Allocate(bare));
    };
    const auto withOrder = stateless(true);
    CHECK(std::find(withOrder.begin(), withOrder.end(), 1u) != withOrder.end());
    CHECK(std::find(withOrder.begin(), withOrder.end(), 2u) == withOrder.end());
    const auto byScore = stateless(false);
    CHECK(std::find(byScore.begin(), byScore.end(), 2u) != byScore.end());
    CHECK(std::find(byScore.begin(), byScore.end(), 1u) == byScore.end());
}

TEST_CASE("effect repeat order: the absence window has a floor, and the lead's margin a range")
{
    // fHomeKeyMemorySec = 0 (home keys off): the order still keeps a gone
    // leader for 10 s (EffectRepeat::kMinAbsenceSec). D leaves for 5 s and
    // leads again; gone 15 s it comes back new, behind F2 (0.3 under the
    // margin).
    auto in = Page(2, { Cand(1, 5.0, kFrost), Cand(2, 4.7, kFrost), Cand(3, 4.0, kFire) });
    in.settings.homeKeyMemorySec = 0.0f;
    for (const std::int64_t awaySec : { 5LL, 15LL }) {
        in.memory = SA::PageMemory{};
        auto out = Allocate(in);
        REQUIRE(out.effectRank == std::vector<std::uint32_t>{ 0, 1, 0 });
        auto away = in;
        away.candidates.erase(away.candidates.begin());
        away.memory = out.memory;
        away.nowNs += awaySec * 1'000'000'000LL;
        out = Allocate(away);
        auto back = in;
        back.memory = out.memory;
        back.nowNs = away.nowNs + 1'000'000'000LL;
        // ...measured from when D was last a ranked row: 6 s, then 16 s.
        out = Allocate(back);
        CHECK(out.effectRank[0] == (awaySec == 5 ? 0u : 1u));
    }
    // The lead's margin: ln(1 + fChallengerMargin), the margin clamped to
    // [0.25, 1].
    CHECK(ER::LeadMargin(0.5f) == doctest::Approx(std::log(1.5)));
    CHECK(ER::LeadMargin(0.0f) == doctest::Approx(std::log(1.25)));
    CHECK(ER::LeadMargin(10.0f) == doctest::Approx(std::log(2.0)));
    CHECK(ER::LeadMargin(std::numeric_limits<float>::quiet_NaN()) == doctest::Approx(std::log(1.5)));
}

TEST_CASE("effect repeat order: a leader that is not a candidate keeps its place for the home-key window")
{
    // D leads frost; it is used up (not a candidate) for 30 s: F2 is the only
    // ranked frost row, at full score; D back within fHomeKeyMemorySec (60 s)
    // leads again. Gone past the window, it comes back new, behind F2 (it
    // is within the margin of it).
    auto in = Page(2, { Cand(1, 5.0, kFrost), Cand(2, 4.7, kFrost), Cand(3, 4.0, kFire) });
    auto out = Allocate(in);
    REQUIRE(out.effectRank == std::vector<std::uint32_t>{ 0, 1, 0 });
    auto away = in;
    away.candidates.erase(away.candidates.begin());
    away.memory = out.memory;
    away.nowNs += 30'000'000'000LL;
    out = Allocate(away);
    CHECK(out.effectRank == std::vector<std::uint32_t>{ 0, 0 });
    CHECK(out.memory.effectOrder.size() == 3u);   // D kept, uncounted
    in.memory = out.memory;
    in.nowNs = away.nowNs + 1'000'000'000LL;
    out = Allocate(in);
    CHECK(out.effectRank == std::vector<std::uint32_t>{ 0, 1, 0 });

    away.memory = out.memory;
    away.nowNs = in.nowNs + 1'000'000'000LL;
    for (int k = 0; k < 2; ++k) {
        out = Allocate(away);
        away.memory = out.memory;
        away.nowNs += 61'000'000'000LL;
    }
    CHECK(out.memory.effectOrder.size() == 2u);   // D dropped
    in.memory = out.memory;
    in.nowNs = away.nowNs;
    out = Allocate(in);
    CHECK(out.effectRank == std::vector<std::uint32_t>{ 1, 0, 0 });
}

TEST_CASE("effect repeat hold: an override marking the incumbent in place does not free its twin")
{
    // F1 (5.0) holds key 0, X (4.5) key 1, Y (4.4) key 2; F1's twin F2 (4.9)
    // waits off the page at 4.21. An override of F1 (ammo, a soul gem: the
    // quiet prompts mark in place) turns key 0 into an override key. F1 is a
    // candidate all along and leads its cluster: F2 stays discounted and
    // nothing moves, on the way in or out.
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
    // F1 there for 15 s (pinned, placed by a rule). F1 still leads its
    // cluster: F2 stays discounted, nothing moves, on the way in or out.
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
    // chance of a roll; weighed as the page weighs it, the second of its
    // cluster, it competes at 2.95 - 0.69 = 2.26, under the cut (rel 0.44).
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
    // leaves the seat, so the cut is its 2.5; the draw weighs each row by
    // its place in its cluster: frost 2 at 2.26, fire 4 at 1.91, shock 5
    // (second to shock 6) at 1.76 -- frost 2 leads, under the cut.
    const auto out = Allocate(in);
    REQUIRE(out.wildcard.rolled);
    CHECK(out.wildcard.pool == 3u);
    namespace WP = Huginn::Core::Wildcard;
    CHECK(out.wildcard.topWeight == doctest::Approx(WP::Weight(WP::Relevance(2.95 + std::log(0.5), 2.5), 1.0)));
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

TEST_CASE("effect repeat wildcard: the seat's row moves over the weakest row as the page weighs it (review 2, finding 4)")
{
    // Four keys, the last the seat, showing S (4.8). F1 (5.0) and F2 (frost,
    // 4.6: second, 3.91 after its term) and Y (shock 4.0) on the others; Z
    // (fire 3.0) off the page. A roll moves S to the weakest key: by raw
    // score that was Y's (4.0), leaving two frost spells and dropping the
    // unique effect; weighed as the page weighs them it is F2's (3.91), and
    // the cut is 3.91 too.
    auto in = Page(4, { Cand(1, 5.0, kFrost), Cand(7, 4.8, kShock + 1), Cand(2, 4.6, kFrost), Cand(4, 4.0, kShock),
        Cand(3, 3.0, kFire) });
    for (auto& s : in.slots) s.wildcardsEnabled = true;
    for (auto& c : in.candidates) c.sd = 1.0;
    Seat(in, { 1, 2, 4, 7 });
    auto out = Allocate(in);
    REQUIRE(Shown(in, out) == std::vector<std::uint32_t>{ 1, 2, 4, 7 });
    in.memory = out.memory;
    in.wildcard.roll = true;
    in.wildcard.uRoll = 0.0;
    in.wildcard.uDraw = 0.0;
    out = Allocate(in);
    REQUIRE(out.wildcard.rolled);
    CHECK(out.wildcard.movedTo == 1u);   // F2's key
    CHECK(out.wildcard.left == 2u);      // F2 (row 2)
    namespace WP = Huginn::Core::Wildcard;
    CHECK(out.wildcard.topWeight == doctest::Approx(WP::Weight(WP::Relevance(3.0, 4.6 + std::log(0.5)), 1.0)));
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 1, 7, 4, 3 });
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

TEST_CASE("effect repeat: the wildcard is not discounted, and leads its cluster by its score")
{
    // Three keys, the last the wildcard's seat. The cached wildcard is a
    // frost spell scoring ABOVE the ranked frost spell: it is a ranked row
    // like any other, so it leads frost, and the page already shows a frost
    // spell on the seat: frost 1 is the second (3.0 - 0.69 < 2.9) and the
    // other keys show shock and fire.
    auto in = Page(3, { Cand(7, 3.5, kFrost), Cand(1, 3.0, kFrost), Cand(4, 2.9, kShock), Cand(3, 2.8, kFire) });
    for (auto& s : in.slots) s.wildcardsEnabled = true;
    in.wildcard.pinned = 0;   // row 0, form 7
    const auto out = Allocate(in);
    const auto page = SA::PageOf(in, out);
    CHECK(out.wildcard.seat == 2u);
    CHECK(page[2].kind == SA::Kind::Wildcard);
    CHECK(page[2].formID == 7u);
    CHECK(Shown(in, out) == std::vector<std::uint32_t>{ 4, 3, 7 });
    CHECK(out.effectRank == std::vector<std::uint32_t>{ 0, 1, 0, 0 });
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
    CHECK(fresh.memory.effectOrder.empty());
}

TEST_CASE("effect repeat: the cluster order starts over with the layout, and is empty when the discount is off")
{
    auto in = Page(2, { Cand(1, 3.0, kFrost), Cand(2, 2.9, kFrost), Cand(3, 2.5, kFire) });
    auto out = Allocate(in);
    REQUIRE(out.memory.effectOrder.size() == 3u);
    // A remembered order the layout's generation does not match is not read:
    // frost 2 listed first, by score it is second.
    in.memory.effectOrder = { { 2, kFrost, in.nowNs }, { 1, kFrost, in.nowNs } };
    in.generationMatches = false;
    out = Allocate(in);
    CHECK(out.effectRank == std::vector<std::uint32_t>{ 0, 1, 0 });
    in.generationMatches = true;
    out = Allocate(in);
    CHECK(out.effectRank == std::vector<std::uint32_t>{ 1, 0, 0 });
    in.settings.effectRepeat = false;
    out = Allocate(in);
    CHECK(out.memory.effectOrder.empty());
    CHECK(out.effectRank.empty());
}

TEST_CASE("effect repeat: a snapshot carries the keys, the settings and the cluster order")
{
    auto in = Page(3, { Cand(1, 3.0, kFrost), Cand(2, 2.9, kFrost), Cand(3, 2.5, kFire) });
    in.settings.effectDiscount = 0.25f;
    in.settings.effectFree = 2;
    SA::Snapshot snap;
    snap.tag = "eff";
    snap.in = in;
    const std::string text = SA::WriteSnapshot(snap, nullptr);
    CHECK(text.find("EFF 1 0.25 2\n") != std::string::npos);
    CHECK(text.find("EORD") == std::string::npos);
    std::vector<SA::Snapshot> back;
    std::string err;
    REQUIRE(SA::ReadSnapshots(text, back, &err));
    REQUIRE(back.size() == 1);
    CHECK(back[0].in.settings.effectDiscount == 0.25f);
    CHECK(back[0].in.settings.effectFree == 2u);
    CHECK(back[0].in.candidates[1].effectKey == kFrost);
    CHECK(back[0].in.candidates[2].effectKey == kFire);
    CHECK(SA::WriteSnapshot(back[0], nullptr) == text);

    // The cluster order (PageMemory::effectOrder) rides on its own EORD line.
    snap.in.memory.effectOrder = { { 2, kFrost, 42 }, { 3, kFire, in.nowNs }, { 1, kFrost, -7 } };
    const std::string ordered = SA::WriteSnapshot(snap, nullptr);
    CHECK(ordered.find("EORD ") != std::string::npos);
    back.clear();
    REQUIRE(SA::ReadSnapshots(ordered, back, &err));
    REQUIRE(back.size() == 1);
    CHECK(back[0].in.memory.effectOrder == snap.in.memory.effectOrder);
    CHECK(SA::WriteSnapshot(back[0], nullptr) == ordered);
    snap.in.memory.effectOrder.clear();

    // No keys: no EFF line (the recorded fixtures stay as written).
    for (auto& c : in.candidates) c.effectKey = 0;
    snap.in = in;
    CHECK(SA::WriteSnapshot(snap, nullptr).find("EFF") == std::string::npos);
}
