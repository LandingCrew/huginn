// Host tests for skill gear (0.24.64): src/core/SkillGear.h (what it is, when
// it beats what is worn), core/HardGates.h GateGear (when it is offered) and
// src/core/GearPutBack.h (what it took off, offered back).

#include "core/GearPutBack.h"
#include "core/HardGates.h"
#include "core/SkillGear.h"

#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

using namespace Huginn::Core;
using Effect::Col;
using Needs::NeedId;
using SkillGear::Mask;
using SkillGear::Piece;
using SkillGear::PutBack;
using What = PutBack::What;

namespace
{
    Mask Holding(std::initializer_list<NeedId> on)
    {
        std::array<float, Needs::kNeedCount> need{};
        for (const auto n : on) need[static_cast<std::size_t>(n)] = 1.0f;
        return SkillGear::InHand(need);
    }

    SkillGear::Values Fortifies(std::initializer_list<std::pair<Col, float>> effects)
    {
        SkillGear::Values v;
        for (const auto& [col, mag] : effects) v.Add(col, mag);
        return v;
    }

    const Mask kBow = Holding({ NeedId::loadout_archery });
    const Mask kSword = Holding({ NeedId::loadout_one_handed });

    constexpr std::uint32_t kCircletSlots = 0x1000, kHoodSlots = 0x9002, kGloveSlots = 0x8;
    constexpr Piece kCirclet{ 0xFC02C, 37, kCircletSlots };
    constexpr Piece kHood{ 0x100, 5, kHoodSlots };

    /// The put-back as the registry runs it: on the skills held.
    struct Hands
    {
        SkillGear::HeldSkills skills;
        bool Tick(PutBack& p, Mask inHand, std::int64_t t) { return p.Tick(skills.Update(inHand, t), t); }
    };

    std::vector<What> Whats(PutBack& p)
    {
        std::vector<What> out;
        for (const auto& n : p.TakeNotes()) out.push_back(n.what);
        return out;
    }
}

TEST_CASE("skill gear: the skills in hand are the need vector's loadouts")
{
    CHECK(Holding({}) == 0);
    CHECK(kBow != 0);
    CHECK((kBow & kSword) == 0);
    CHECK(Holding({ NeedId::loadout_archery, NeedId::loadout_one_handed }) == (kBow | kSword));
    CHECK(Holding({ NeedId::loadout_staff, NeedId::loadout_quarterstaff }) == 0);
    // Below the line is not in hand.
    std::array<float, Needs::kNeedCount> half{};
    half[static_cast<std::size_t>(NeedId::loadout_archery)] = 0.49f;
    CHECK(SkillGear::InHand(half) == 0);
    half[static_cast<std::size_t>(NeedId::loadout_archery)] = 0.5f;
    CHECK(SkillGear::InHand(half) == kBow);
}

TEST_CASE("skill gear: every loadout reads its own skill's column")
{
    const std::pair<NeedId, Col> want[] = {
        { NeedId::loadout_archery, Col::fortify_skill_archery },
        { NeedId::loadout_one_handed, Col::fortify_skill_one_handed },
        { NeedId::loadout_two_handed, Col::fortify_skill_two_handed },
        { NeedId::loadout_shield, Col::fortify_skill_block },
        { NeedId::loadout_destruction, Col::fortify_skill_destruction },
        { NeedId::loadout_conjuration, Col::fortify_skill_conjuration },
        { NeedId::loadout_restoration, Col::fortify_skill_restoration },
        { NeedId::loadout_alteration, Col::fortify_skill_alteration },
        { NeedId::loadout_illusion, Col::fortify_skill_illusion },
    };
    for (const auto& [need, col] : want) {
        CHECK(Fortifies({ { col, 15.0f } }).Skills() == Holding({ need }));
    }
}

TEST_CASE("skill gear: ordinary armour is not, and the rest of an enchantment does not count")
{
    CHECK(Fortifies({}).Skills() == 0);
    CHECK(Fortifies({ { Col::resist_fire, 40.0f }, { Col::fortify_skill_smithing, 12.0f } }).Skills() == 0);
    CHECK(Fortifies({ { Col::fortify_skill_archery, 0.0f } }).Skills() == 0);
    const auto v = Fortifies({ { Col::fortify_skill_archery, 15.0f }, { Col::resist_fire, 40.0f } });
    CHECK(v.Skills() == kBow);
    CHECK(v.Over(kBow) == 15.0f);
    CHECK(v.Over(kSword) == 0.0f);
}

TEST_CASE("skill gear: beats what it would take off, over the skills in hand")
{
    const auto circlet = Fortifies({ { Col::fortify_skill_archery, 15.0f } });
    CHECK(SkillGear::BeatsWorn(circlet, kBow, 0.0f));         // over plain armour, however good its rating
    CHECK_FALSE(SkillGear::BeatsWorn(circlet, kSword, 0.0f)); // worth nothing with a sword
    CHECK_FALSE(SkillGear::BeatsWorn(circlet, 0, 0.0f));
    CHECK(SkillGear::BeatsWorn(circlet, kBow, 10.0f));
    CHECK_FALSE(SkillGear::BeatsWorn(circlet, kBow, 15.0f));  // the same again is not better
    CHECK_FALSE(SkillGear::BeatsWorn(circlet, kBow, 8.0f + 8.0f));   // two worn pieces, together
    // Two skills in hand add up.
    const auto both = Fortifies({ { Col::fortify_skill_one_handed, 10.0f }, { Col::fortify_skill_block, 10.0f } });
    CHECK(SkillGear::BeatsWorn(both, Holding({ NeedId::loadout_one_handed, NeedId::loadout_shield }), 15.0f));
    CHECK_FALSE(SkillGear::BeatsWorn(both, kSword, 15.0f));
    // What it takes off: by biped slots. A circlet shares one with the hood.
    CHECK(SkillGear::Conflict(kCircletSlots, kHoodSlots));
    CHECK_FALSE(SkillGear::Conflict(kCircletSlots, kGloveSlots));
}

TEST_CASE("skill gear: only a shield takes the left hand")
{
    CHECK(SkillGear::TakesLeftHand(SkillGear::kShieldSlot, true));
    CHECK_FALSE(SkillGear::TakesLeftHand(SkillGear::kShieldSlot, false));
    CHECK_FALSE(SkillGear::TakesLeftHand(kCircletSlots | kHoodSlots | kGloveSlots, true));
}

TEST_CASE("hard gates: armour at a station, with its skill in hand, or to put back")
{
    using Gate::Craft;
    using Gate::GateGear;
    using Gate::Gear;
    using Gate::GearDrop;

    // Craft gear, as before 0.24.64.
    const Gear smithing{ .crafts = { .smithing = true }, .craftBeatsWorn = true };
    CHECK(GateGear(smithing, Craft::Smithing, kBow) == GearDrop::None);
    CHECK(GateGear(smithing, Craft::Alchemy, kBow) == GearDrop::NoWorkstation);
    CHECK(GateGear(smithing, Craft::None, 0) == GearDrop::NoWorkstation);

    // Skill gear: with the skill, and only where it beats what is worn.
    Gear archery{ .skills = kBow, .skillBeatsWorn = true };
    CHECK(GateGear(archery, Craft::None, kBow) == GearDrop::None);
    CHECK(GateGear(archery, Craft::None, kBow | kSword) == GearDrop::None);
    CHECK(GateGear(archery, Craft::None, kSword) == GearDrop::SkillNotInHand);
    CHECK(GateGear(archery, Craft::Smithing, 0) == GearDrop::SkillNotInHand);   // a bench is no reason

    // Both kinds: either condition.
    const Gear both{ .crafts = { .smithing = true }, .craftBeatsWorn = true, .skills = kBow, .skillBeatsWorn = true };
    CHECK(GateGear(both, Craft::Smithing, 0) == GearDrop::None);
    CHECK(GateGear(both, Craft::None, kBow) == GearDrop::None);
    CHECK(GateGear(both, Craft::None, 0) != GearDrop::None);

    // A condition met by the kind that does not beat what is worn is not enough.
    const Gear weakCraft{ .crafts = { .smithing = true }, .skills = kBow, .skillBeatsWorn = true };
    CHECK(GateGear(weakCraft, Craft::Smithing, kSword) == GearDrop::SkillNotInHand);

    // With the skill in hand but nothing gained by it, the bench is what it waits for.
    const Gear weakSkill{ .crafts = { .smithing = true }, .craftBeatsWorn = true, .skills = kBow };
    CHECK(GateGear(weakSkill, Craft::None, kBow) == GearDrop::NoWorkstation);

    // The put-back passes anywhere.
    CHECK(GateGear({ .putBack = true }, Craft::None, 0) == GearDrop::None);

    // Not due (its gear's skill in hand): dropped for a reason that frees a
    // combat-locked key. In its own right it is still offered.
    CHECK(GateGear({ .putBackWaits = true }, Craft::None, kBow) == GearDrop::SkillNotInHand);
    CHECK(GateGear({ .putBackWaits = true }, Craft::None, 0) == GearDrop::SkillNotInHand);
    Gear waitsToo = smithing;
    waitsToo.putBackWaits = true;
    CHECK(GateGear(waitsToo, Craft::Smithing, kBow) == GearDrop::None);
    CHECK(GateGear(waitsToo, Craft::None, kBow) == GearDrop::SkillNotInHand);
    CHECK(GateGear({ .skills = kBow, .skillBeatsWorn = true, .putBackWaits = true }, Craft::None, kBow) == GearDrop::None);

    // A shield that would knock out what the left hand holds: neither for its
    // skill nor back on. Craft gear at its bench still goes on.
    CHECK(GateGear({ .skills = kBow, .skillBeatsWorn = true, .takesLeftHand = true }, Craft::None, kBow) ==
          GearDrop::SkillNotInHand);
    CHECK(GateGear({ .putBack = true, .takesLeftHand = true }, Craft::None, 0) == GearDrop::SkillNotInHand);
    Gear craftShield = smithing;
    craftShield.takesLeftHand = true;
    CHECK(GateGear(craftShield, Craft::Smithing, 0) == GearDrop::None);
    CHECK(GateGear(craftShield, Craft::None, 0) == GearDrop::NoWorkstation);

    // At a station, not over gear worn for its craft; better craft gear still goes on.
    CHECK(GateGear({ .putBack = true, .overStationGear = true }, Craft::Smithing, 0) != GearDrop::None);
    archery.overStationGear = true;
    CHECK(GateGear(archery, Craft::Smithing, kBow) == GearDrop::NoWorkstation);
    Gear betterCraft = smithing;
    betterCraft.overStationGear = true;
    CHECK(GateGear(betterCraft, Craft::Smithing, kBow) == GearDrop::None);
}

TEST_CASE("skill gear: a skill is held for 2 s after it leaves the hands")
{
    SkillGear::HeldSkills h;
    CHECK(h.Held() == 0);
    CHECK(h.Update(kBow, 10000) == kBow);
    CHECK(h.Update(0, 10100) == kBow);              // a one-tick flicker frees nothing
    CHECK(h.Update(kBow, 10200) == kBow);
    CHECK(h.Update(kSword, 11000) == (kBow | kSword));
    CHECK(h.Update(kSword, 12199) == (kBow | kSword));
    CHECK(h.Update(kSword, 12200) == kSword);       // 2 s after the bow was last out
    CHECK(h.Update(0, 14199) == kSword);
    CHECK(h.Update(0, 14200) == 0);
}

// The gate offers skill gear, the put-back what it took off, off one reading:
// at every tick exactly one of them may, whatever the hands do.
TEST_CASE("put-back: exactly one of the two sides holds")
{
    PutBack p;
    std::int64_t t = 10000;
    Hands hands;
    (void)hands.Tick(p, kBow, t);
    p.OnUnequip(kHood, 0, t);
    p.OnEquip(kCirclet, kBow, t);
    for (int i = 0; i < 2000; ++i) {
        const Mask inHand = (i % 37 < 12) ? kBow : (i % 5 < 2 ? kSword : Mask{ 0 });
        (void)hands.Tick(p, inHand, t += 100);
        const Gate::Gear gear{ .skills = kBow, .skillBeatsWorn = true };
        const bool gearMay = Gate::GateGear(gear, Gate::Craft::None, hands.skills.Held()) == Gate::GearDrop::None;
        CHECK(gearMay != p.IsDue(kHood.form, kHood.uid));
    }
}

TEST_CASE("put-back: remembered in either event order, due after 2 s without the skill")
{
    for (const bool offFirst : { true, false }) {
        CAPTURE(offFirst);
        PutBack p;
        std::int64_t t = 10000;
        if (offFirst) {
            p.OnUnequip(kHood, 0, t);
            p.OnEquip(kCirclet, kBow, t + 40);
        }
        else {
            p.OnEquip(kCirclet, kBow, t);
            p.OnUnequip(kHood, 0, t + 40);
        }
        CHECK(Whats(p) == std::vector{ What::Remembered });
        CHECK(p.Remembers(kHood.form, kHood.uid));
        CHECK_FALSE(p.IsDue(kHood.form, kHood.uid));

        // While the bow is out it is never due.
        Hands hands;
        for (int i = 0; i < 100; ++i) CHECK_FALSE(hands.Tick(p, kBow, t += 100));
        CHECK_FALSE(p.IsDue(kHood.form, kHood.uid));

        // Put away: due after 2 s, once; a flicker of the bow starts it over.
        CHECK_FALSE(hands.Tick(p, 0, t += 1900));
        CHECK_FALSE(hands.Tick(p, kBow, t += 50));
        CHECK_FALSE(hands.Tick(p, kSword, t += 1950));
        CHECK(hands.Tick(p, kSword, t += 50));
        CHECK(p.IsDue(kHood.form, kHood.uid));
        CHECK_FALSE(p.IsDue(kHood.form, 0));                 // a plain copy
        CHECK_FALSE(p.IsDue(kHood.form, 6));                 // another stack of the form
        CHECK_FALSE(p.IsDue(kCirclet.form, kCirclet.uid));
        CHECK_FALSE(hands.Tick(p, 0, t += 100));

        // The bow again: not due, at once.
        CHECK(hands.Tick(p, kBow, t += 100));
        CHECK_FALSE(p.IsDue(kHood.form, kHood.uid));
    }
}

TEST_CASE("put-back: only what skill gear took off")
{
    PutBack p;
    // Ordinary armour for ordinary armour.
    p.OnUnequip(kHood, 0, 1000);
    p.OnEquip({ 0x200, 0, kHoodSlots }, 0, 1010);
    // Skill gear, but the gloves came off for something else.
    p.OnUnequip({ 0x300, 0, kGloveSlots }, 0, 5000);
    p.OnEquip(kCirclet, kBow, 5010);
    // Off and on too far apart.
    p.OnUnequip(kCirclet, kBow, 10000);
    p.OnUnequip(kHood, 0, 20000);
    p.OnEquip(kCirclet, kBow, 20000 + SkillGear::kPairMs + 1);
    (void)p.Tick(0, 60000);
    CHECK(p.TakeNotes().empty());
    CHECK_FALSE(p.IsDue(kHood.form, kHood.uid));
}

TEST_CASE("put-back: ends when the piece is back on, the gear is off, or the piece is gone")
{
    const auto swapped = [] {
        PutBack p;
        p.OnUnequip(kHood, 0, 1000);
        p.OnEquip(kCirclet, kBow, 1010);
        CHECK(p.Tick(0, 5000));
        CHECK(p.IsDue(kHood.form, kHood.uid));
        (void)p.TakeNotes();
        return p;
    };
    SUBCASE("back on, either event order")
    {
        for (const bool offFirst : { true, false }) {
            CAPTURE(offFirst);
            auto p = swapped();
            if (offFirst) p.OnUnequip(kCirclet, kBow, 6000);
            p.OnEquip(kHood, 0, 6010);
            if (!offFirst) p.OnUnequip(kCirclet, kBow, 6020);
            CHECK(Whats(p) == std::vector{ What::BackOn });
            CHECK_FALSE(p.IsDue(kHood.form, kHood.uid));
            (void)p.Tick(0, 60000);
            CHECK_FALSE(p.Remembers(kHood.form, kHood.uid));
            CHECK(p.TakeNotes().empty());
        }
    }
    SUBCASE("the gear off, nothing in its place")
    {
        auto p = swapped();
        p.OnUnequip(kCirclet, kBow, 6000);
        CHECK_FALSE(p.IsDue(kHood.form, kHood.uid));
        (void)p.Tick(0, 6000 + SkillGear::kPairMs + 1);
        CHECK(Whats(p) == std::vector{ What::GearOff });
        CHECK_FALSE(p.Remembers(kHood.form, kHood.uid));
    }
    SUBCASE("gone from the inventory")
    {
        auto p = swapped();
        p.KeepCarried([](const Piece& x) { return x.form == kHood.form; });
        CHECK(p.IsDue(kHood.form, kHood.uid));
        p.KeepCarried([](const Piece&) { return false; });
        CHECK(Whats(p) == std::vector{ What::Gone });
        CHECK_FALSE(p.IsDue(kHood.form, kHood.uid));
    }
    SUBCASE("cleared")
    {
        auto p = swapped();
        p.Clear();
        CHECK_FALSE(p.Remembers(kHood.form, kHood.uid));
    }
}

TEST_CASE("put-back: skill gear replaced by skill gear keeps the plain armour under both")
{
    constexpr Piece swordCirclet{ 0x400, 8, kCircletSlots };
    for (const bool offFirst : { true, false }) {
        CAPTURE(offFirst);
        PutBack p;
        p.OnUnequip(kHood, 0, 1000);
        p.OnEquip(kCirclet, kBow, 1010);
        if (offFirst) p.OnUnequip(kCirclet, kBow, 20000);
        p.OnEquip(swordCirclet, kSword, 20010);
        if (!offFirst) p.OnUnequip(kCirclet, kBow, 20020);

        CHECK_FALSE(p.Tick(kSword, 30000));        // the new gear's skill is what holds it
        CHECK(p.Tick(kBow, 40000));
        CHECK(p.IsUndo(kHood.form, kHood.uid, 40000));
        CHECK(p.IsDue(kHood.form, kHood.uid));
        CHECK_FALSE(p.Remembers(kCirclet.form, kCirclet.uid));
        CHECK(Whats(p) == std::vector{ What::Remembered, What::Remembered });
    }
}

TEST_CASE("put-back: outgrown gear is not offered back, the armour under it is")
{
    constexpr Piece better{ 0x401, 8, kCircletSlots };
    for (const Mask mask : { kBow, static_cast<Mask>(kBow | kSword) }) {   // the same skills, or more
        for (const bool offFirst : { true, false }) {
            CAPTURE(offFirst);
            // The weaker circlet worn from before: nothing to remember.
            PutBack p;
            if (offFirst) p.OnUnequip(kCirclet, kBow, 1000);
            p.OnEquip(better, mask, 1010);
            if (!offFirst) p.OnUnequip(kCirclet, kBow, 1020);
            CHECK(p.TakeNotes().empty());
            (void)p.Tick(0, 10000);
            CHECK_FALSE(p.IsDue(kCirclet.form, kCirclet.uid));

            // ... and with a hood under it: the hood, carried forward.
            PutBack q;
            q.OnUnequip(kHood, 0, 1000);
            q.OnEquip(kCirclet, kBow, 1010);
            if (offFirst) q.OnUnequip(kCirclet, kBow, 20000);
            q.OnEquip(better, mask, 20010);
            if (!offFirst) q.OnUnequip(kCirclet, kBow, 20020);
            CHECK(q.Tick(0, 30000));
            CHECK(q.IsDue(kHood.form, kHood.uid));
            CHECK_FALSE(q.Remembers(kCirclet.form, kCirclet.uid));
        }
    }
    // Gear for another skill is remembered: the bow is put away for a sword.
    PutBack p;
    p.OnUnequip(kCirclet, kBow, 1000);
    p.OnEquip({ 0x400, 8, kCircletSlots }, kSword, 1010);
    CHECK(p.Tick(kBow, 10000));
    CHECK(p.IsDue(kCirclet.form, kCirclet.uid));
    CHECK_FALSE(p.IsUndo(kCirclet.form, kCirclet.uid, 10000));   // with the bow it is a pick
    (void)p.Tick(0, 10100);
    CHECK(p.IsUndo(kCirclet.form, kCirclet.uid, 10100));
}

TEST_CASE("put-back: a press on it is an undo, before its equip event or just after")
{
    PutBack p;
    p.OnUnequip(kHood, 0, 1000);
    p.OnEquip(kCirclet, kBow, 1010);
    (void)p.Tick(kBow, 2000);
    CHECK_FALSE(p.IsUndo(kHood.form, kHood.uid, 2000));   // not offered yet
    (void)p.Tick(0, 5000);
    CHECK(p.IsUndo(kHood.form, kHood.uid, 5000));
    CHECK(p.IsUndo(kHood.form, 0, 5000));
    CHECK_FALSE(p.IsUndo(kCirclet.form, kCirclet.uid, 5000));
    p.OnUnequip(kCirclet, kBow, 6000);
    p.OnEquip(kHood, 0, 6010);
    CHECK(p.IsUndo(kHood.form, 0, 6020));                  // Wheeler: the equip came first
    CHECK_FALSE(p.IsDue(kHood.form, kHood.uid));
    CHECK_FALSE(p.IsUndo(kHood.form, 0, 6010 + SkillGear::kPairMs + 1));

    // Put on by hand while the bow was out: never offered, so never an undo.
    PutBack q;
    q.OnUnequip(kHood, 0, 1000);
    q.OnEquip(kCirclet, kBow, 1010);
    (void)q.Tick(kBow, 5000);
    q.OnEquip(kHood, 0, 5010);
    CHECK_FALSE(q.IsUndo(kHood.form, kHood.uid, 5020));
}

TEST_CASE("put-back: plain copies of an enchanted piece are not it")
{
    PutBack p;
    p.OnUnequip(kHood, 0, 1000);
    p.OnEquip(kCirclet, kBow, 1010);
    CHECK(p.Tick(0, 5000));
    CHECK(p.Remembers(kHood.form, kHood.uid));
    CHECK_FALSE(p.Remembers(kHood.form, 0));
    CHECK_FALSE(p.IsDue(kHood.form, 0));
    // A plain copy does not keep the memory of a piece that is gone.
    p.KeepCarried([](const Piece& x) { return SkillGear::IsPiece(x, kHood.form, 0); });
    CHECK_FALSE(p.Remembers(kHood.form, kHood.uid));

    // Taken off with no uniqueID on the event: any stack of the form may be it.
    PutBack q;
    q.OnUnequip({ kHood.form, 0, kHoodSlots }, 0, 1000);
    q.OnEquip(kCirclet, kBow, 1010);
    CHECK(q.Tick(0, 5000));
    CHECK(q.IsDue(kHood.form, 0));
    CHECK(q.IsDue(kHood.form, kHood.uid));
}

TEST_CASE("put-back: a press on a key that still shows it, the bow drawn again, is an undo")
{
    for (const bool equipFirst : { false, true }) {   // Wheeler equips before it says so
        CAPTURE(equipFirst);
        PutBack p;
        p.OnUnequip(kHood, 0, 1000);
        p.OnEquip(kCirclet, kBow, 1010);
        CHECK(p.Tick(0, 5000));
        CHECK(p.Tick(kBow, 5100));
        CHECK_FALSE(p.IsDue(kHood.form, kHood.uid));
        CHECK(p.Remembers(kHood.form, kHood.uid));   // gathered, and dropped for its reason
        if (equipFirst) {
            p.OnUnequip(kCirclet, kBow, 5200);
            p.OnEquip(kHood, 0, 5210);
        }
        CHECK(p.IsUndo(kHood.form, kHood.uid, 5220));
    }
}

TEST_CASE("put-back: a doubled event is one memory")
{
    PutBack p;
    p.OnUnequip(kHood, 0, 1000);
    p.OnEquip(kCirclet, kBow, 1010);
    p.OnUnequip(kHood, 0, 1020);
    CHECK(Whats(p) == std::vector{ What::Remembered });
}

// The player takes every offer the moment it is made, weapons held fixed: the
// two pieces must come to rest, in either event order, whatever is worn under.
TEST_CASE("put-back: pieces never trade places forever")
{
    struct Owned
    {
        Piece piece;
        SkillGear::Values values;
        float smithing = 0.0f;
    };
    const std::vector<Owned> owned{
        { kHood, {} },
        { kCirclet, Fortifies({ { Col::fortify_skill_archery, 15.0f } }) },
        { { 0x400, 8, kCircletSlots }, Fortifies({ { Col::fortify_skill_one_handed, 12.0f } }) },
        { { 0x500, 9, kHoodSlots }, Fortifies({ { Col::fortify_skill_archery, 20.0f } }) },
        { { 0x600, 10, kHoodSlots }, {} },
        // At a forge: plain gloves, smithing gloves, one-handed gauntlets, and a
        // pair that is a little of both.
        { { 0x700, 11, kGloveSlots }, {} },
        { { 0x701, 12, kGloveSlots }, {}, 20.0f },
        { { 0x702, 13, kGloveSlots }, Fortifies({ { Col::fortify_skill_one_handed, 15.0f } }) },
        { { 0x703, 14, kGloveSlots }, Fortifies({ { Col::fortify_skill_one_handed, 5.0f } }), 10.0f },
    };
    struct Step
    {
        Mask inHand;
        bool forge = false;
    };
    const std::vector<Step> steps{ { kBow }, { 0 }, { kSword }, { kSword, true }, { kBow, true }, { kBow }, { kSword },
                                   { 0, true }, { 0 }, { kSword, true }, { kSword },
                                   { static_cast<Mask>(kBow | kSword), true }, { 0 } };

    for (const bool offFirst : { true, false }) {
        for (std::size_t start = 0; start < owned.size(); ++start) {
            CAPTURE(offFirst);
            CAPTURE(start);
            PutBack p;
            std::set<std::size_t> worn{ start };
            std::int64_t t = 10000;
            Hands hands;
            for (const auto& step : steps) {
                const auto station = step.forge ? Gate::Craft::Smithing : Gate::Craft::None;
                int swaps = 0;
                for (int tick = 0; tick < 300; ++tick) {   // 30 s
                    (void)hands.Tick(p, step.inHand, t += 100);
                    const Mask inHand = hands.skills.Held();
                    for (std::size_t i = 0; i < owned.size(); ++i) {
                        if (worn.contains(i)) continue;
                        const auto& [piece, values, smithing] = owned[i];
                        float under = 0.0f;
                        float underSmithing = 0.0f;
                        for (const auto w : worn) {
                            if (!SkillGear::Conflict(owned[w].piece.slots, piece.slots)) continue;
                            under += owned[w].values.Over(inHand);
                            underSmithing += owned[w].smithing;
                        }
                        const Gate::Gear g{ .crafts = { .smithing = smithing > 0.0f },
                                            .craftBeatsWorn = smithing > underSmithing,
                                            .skills = values.Skills(),
                                            .skillBeatsWorn = SkillGear::BeatsWorn(values, inHand, under),
                                            .putBack = p.IsDue(piece.form, piece.uid),
                                            .putBackWaits = p.Remembers(piece.form, piece.uid) &&
                                                            !p.IsDue(piece.form, piece.uid),
                                            .overStationGear = step.forge && underSmithing > 0.0f };
                        if (Gate::GateGear(g, station, inHand) != Gate::GearDrop::None) continue;
                        // On it goes, and off comes what it displaces.
                        std::vector<std::size_t> off;
                        for (const auto w : worn) {
                            if (SkillGear::Conflict(owned[w].piece.slots, piece.slots)) off.push_back(w);
                        }
                        if (!offFirst) p.OnEquip(piece, values.Skills(), t);
                        for (const auto w : off) {
                            p.OnUnequip(owned[w].piece, owned[w].values.Skills(), t);
                            worn.erase(w);
                        }
                        if (offFirst) p.OnEquip(piece, values.Skills(), t);
                        worn.insert(i);
                        ++swaps;
                        break;
                    }
                }
                // Head and hands, each at most: one put-back, then up the
                // pieces that each beat the last (two of them as the last
                // step's skill runs out).
                CHECK(swaps <= 8);
            }
        }
    }
}
