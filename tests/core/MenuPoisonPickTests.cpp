// Host tests for src/core/MenuPoisonPick.h.

#include "core/MenuPoisonPick.h"

#include <doctest/doctest.h>

#include <ostream>

namespace MP = Huginn::Core::MenuPoison;
using MP::DropVerdict;
using MP::HandPoison;
using MP::Matcher;

namespace
{
    // The ranger, 2026-12-07.
    constexpr std::uint32_t kWeaknessFrost = 0x00065A6C;
    constexpr std::uint32_t kDamageMagicka = 0x00073F39;
    constexpr std::uint32_t kBow = 0x00012345;
    constexpr std::uint32_t kSword = 0x00013989;
}

TEST_CASE("menu poison: a poison is applied when it is new on the hand")
{
    const HandPoison bare{ kBow, 0, 0 };
    const HandPoison coated{ kBow, kWeaknessFrost, 1 };
    CHECK(MP::Applied(bare, coated, kWeaknessFrost));
    CHECK_FALSE(MP::Applied(bare, coated, kDamageMagicka));   // not this poison
    CHECK_FALSE(MP::Applied(bare, bare, 0));                  // nothing on it

    SUBCASE("another poison replaced the old coat")
    {
        CHECK(MP::Applied(HandPoison{ kBow, kDamageMagicka, 1 }, coated, kWeaknessFrost));
    }
    SUBCASE("the same coat losing charges with hits is not an application")
    {
        CHECK_FALSE(MP::Applied(HandPoison{ kBow, kWeaknessFrost, 3 }, HandPoison{ kBow, kWeaknessFrost, 2 },
                                kWeaknessFrost));
        CHECK_FALSE(MP::Applied(coated, coated, kWeaknessFrost));
    }
    SUBCASE("the same poison topped up (more charges) is")
    {
        CHECK(MP::Applied(HandPoison{ kBow, kWeaknessFrost, 1 }, HandPoison{ kBow, kWeaknessFrost, 4 },
                          kWeaknessFrost));
    }
    SUBCASE("a different weapon in the hand carrying it counts")
    {
        CHECK(MP::Applied(HandPoison{ kSword, 0, 0 }, coated, kWeaknessFrost));
    }
}

TEST_CASE("menu poison: only the inventory and favourites menus, with no transfer menu open")
{
    CHECK(MP::JudgeDrop("inventory menu", false, false) == DropVerdict::Candidate);
    CHECK(MP::JudgeDrop("favorites menu", false, false) == DropVerdict::Candidate);
    // "menu (just closed)" only when the inventory or favourites menu closed.
    CHECK(MP::JudgeDrop("menu (just closed)", false, true) == DropVerdict::Candidate);
    CHECK(MP::JudgeDrop("menu (just closed)", false, false) == DropVerdict::OtherInput);   // the magic menu

    CHECK(MP::JudgeDrop("", false, true) == DropVerdict::NoMenu);   // a script, an auto-poison mod
    CHECK(MP::JudgeDrop("magic menu", false, true) == DropVerdict::OtherInput);
    // Known gap: a hotkey or the player's own wheel applies poisons too, unrecorded.
    CHECK(MP::JudgeDrop("vanilla hotkey", false, false) == DropVerdict::OtherInput);
    CHECK(MP::JudgeDrop("own wheel", false, false) == DropVerdict::OtherInput);
    CHECK(MP::JudgeDrop("Wheeler wheel", false, false) == DropVerdict::OtherInput);

    // Sold, stored or given: barter, container or gift menu over the inventory.
    CHECK(MP::JudgeDrop("inventory menu", true, false) == DropVerdict::TransferMenu);
    CHECK(MP::JudgeDrop("menu (just closed)", true, true) == DropVerdict::TransferMenu);
    CHECK(MP::JudgeDrop("", true, false) == DropVerdict::TransferMenu);

    CHECK(MP::ToString(DropVerdict::TransferMenu) == "a barter, container or gift menu open");
}

TEST_CASE("menu poison: the drop and the weapon's new poison on one scan make a pick")
{
    Matcher m;
    m.Observe(0, HandPoison{ kBow, 0, 0 }, HandPoison{});   // the baseline
    CHECK(m.Take(0).empty());

    // 19:19:22: applied to the bow in the inventory.
    m.Observe(500, HandPoison{ kBow, kWeaknessFrost, 1 }, HandPoison{});
    m.OnDrop(500, kWeaknessFrost, "inventory menu");
    const auto picks = m.Take(500);
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].poison == kWeaknessFrost);
    CHECK(picks[0].via == "inventory menu");
    CHECK(picks[0].weapon == kBow);
    CHECK_FALSE(picks[0].left);
    CHECK(m.TakeNotes().empty());

    // Once: the coat staying on the bow is not a second application.
    m.Observe(1000, HandPoison{ kBow, kWeaknessFrost, 1 }, HandPoison{});
    CHECK(m.Take(1000).empty());
    // The pick's absorb (a second dose) runs out with the window.
    CHECK(m.Take(500 + Matcher::WINDOW_MS + 1).empty());
    CHECK(m.Idle());
}

TEST_CASE("menu poison: the left hand")
{
    Matcher m;
    m.Observe(0, HandPoison{ kSword, 0, 0 }, HandPoison{ kSword, 0, 0 });
    m.Observe(500, HandPoison{ kSword, 0, 0 }, HandPoison{ kSword, kDamageMagicka, 1 });
    m.OnDrop(500, kDamageMagicka, "favorites menu");
    const auto picks = m.Take(500);
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].left);
    CHECK(picks[0].via == "favorites menu");
}

TEST_CASE("menu poison: the two facts a scan apart still pair, inside the window")
{
    SUBCASE("drop first")
    {
        Matcher m;
        m.Observe(0, HandPoison{ kBow, 0, 0 }, HandPoison{});
        m.OnDrop(0, kDamageMagicka, "inventory menu");
        CHECK(m.Take(0).empty());
        m.Observe(500, HandPoison{ kBow, kDamageMagicka, 1 }, HandPoison{});
        CHECK(m.Take(500).size() == 1);
    }
    SUBCASE("weapon first")
    {
        Matcher m;
        m.Observe(0, HandPoison{ kBow, 0, 0 }, HandPoison{});
        m.Observe(500, HandPoison{ kBow, kDamageMagicka, 1 }, HandPoison{});
        CHECK(m.Take(500).empty());
        m.OnDrop(1000, kDamageMagicka, "menu (just closed)");
        const auto picks = m.Take(1000);
        REQUIRE(picks.size() == 1);
        CHECK(picks[0].via == "menu (just closed)");
    }
    SUBCASE("too far apart: neither counts")
    {
        Matcher m;
        m.Observe(0, HandPoison{ kBow, 0, 0 }, HandPoison{});
        m.Observe(500, HandPoison{ kBow, kDamageMagicka, 1 }, HandPoison{});
        CHECK(m.Take(500).empty());
        std::vector<std::uint32_t> unmatched;
        m.OnDrop(500 + Matcher::WINDOW_MS + 1, kDamageMagicka, "inventory menu");
        CHECK(m.Take(500 + Matcher::WINDOW_MS + 1, &unmatched).empty());   // the application expired
        CHECK(m.Take(500 + 2 * Matcher::WINDOW_MS + 2, &unmatched).empty());
        CHECK(unmatched == std::vector<std::uint32_t>{ kDamageMagicka });
        CHECK(m.Idle());
    }
}

TEST_CASE("menu poison: false picks")
{
    SUBCASE("a drop no weapon took (a script, a mod's own use) expires unmatched")
    {
        Matcher m;
        m.Observe(0, HandPoison{ kBow, 0, 0 }, HandPoison{});
        m.OnDrop(0, kWeaknessFrost, "inventory menu");
        m.Observe(500, HandPoison{ kBow, 0, 0 }, HandPoison{});
        CHECK(m.Take(500).empty());
        std::vector<std::uint32_t> unmatched;
        CHECK(m.Take(Matcher::WINDOW_MS + 1, &unmatched).empty());
        CHECK(unmatched.size() == 1);
        CHECK(m.Idle());
    }
    SUBCASE("a weapon taking a poison with no menu drop (an auto-poison mod, a Huginn key's poison)")
    {
        Matcher m;
        m.Observe(0, HandPoison{ kBow, 0, 0 }, HandPoison{});
        m.Observe(500, HandPoison{ kBow, kWeaknessFrost, 1 }, HandPoison{});
        CHECK(m.Take(500).empty());
        CHECK(m.Take(500 + Matcher::WINDOW_MS + 1).empty());
        CHECK(m.Idle());
        // A later drop of the same poison does not pair with that old coat.
        m.OnDrop(4000, kWeaknessFrost, "inventory menu");
        CHECK(m.Take(4000).empty());
    }
    SUBCASE("a different poison went on the weapon")
    {
        Matcher m;
        m.Observe(0, HandPoison{ kBow, 0, 0 }, HandPoison{});
        m.Observe(500, HandPoison{ kBow, kDamageMagicka, 1 }, HandPoison{});
        m.OnDrop(500, kWeaknessFrost, "inventory menu");
        CHECK(m.Take(500).empty());
    }
    SUBCASE("the coat already on the weapon before the menu")
    {
        Matcher m;
        m.Observe(0, HandPoison{ kBow, kWeaknessFrost, 2 }, HandPoison{});
        m.OnDrop(500, kWeaknessFrost, "inventory menu");
        m.Observe(500, HandPoison{ kBow, kWeaknessFrost, 2 }, HandPoison{});
        CHECK(m.Take(500).empty());
    }
    SUBCASE("the first read is a baseline, not an application")
    {
        Matcher m;
        m.Observe(0, HandPoison{ kBow, kWeaknessFrost, 1 }, HandPoison{});
        m.OnDrop(0, kWeaknessFrost, "inventory menu");
        CHECK(m.Take(0).empty());
    }
    SUBCASE("unreadable hands (a load) reset the baseline")
    {
        Matcher m;
        m.Observe(0, HandPoison{ kBow, 0, 0 }, HandPoison{});
        m.Unreadable();
        m.Observe(500, HandPoison{ kBow, kWeaknessFrost, 1 }, HandPoison{});
        m.OnDrop(500, kWeaknessFrost, "inventory menu");
        CHECK(m.Take(500).empty());
    }
}

TEST_CASE("menu poison: one application pairs with one drop")
{
    Matcher m;
    m.Observe(0, HandPoison{ kBow, 0, 0 }, HandPoison{});
    m.Observe(500, HandPoison{ kBow, kWeaknessFrost, 1 }, HandPoison{});
    m.OnDrop(500, kWeaknessFrost, "inventory menu");
    m.OnDrop(500, kWeaknessFrost, "inventory menu");
    CHECK(m.Take(500).size() == 1);
    std::vector<std::uint32_t> unmatched;
    CHECK(m.Take(500 + Matcher::WINDOW_MS + 1, &unmatched).empty());
    CHECK(unmatched.size() == 1);
}

TEST_CASE("menu poison: Reset forgets everything")
{
    Matcher m;
    m.Observe(0, HandPoison{ kBow, 0, 0 }, HandPoison{});
    m.OnDrop(0, kWeaknessFrost, "inventory menu");
    m.Reset();
    CHECK(m.Idle());
    m.Observe(500, HandPoison{ kBow, kWeaknessFrost, 1 }, HandPoison{});   // a new baseline
    CHECK(m.Take(500).empty());
    CHECK(m.Idle());
}

// LoreRim's Dual Wield Poisoning (DWP_Script): after the right weapon is
// poisoned, with a bare left weapon, it coats the left with the same poison
// and removes one more. One application, one pick, whatever the scan order.
TEST_CASE("menu poison: Dual Wield Poisoning's second dose is the same pick")
{
    const HandPoison bareR{ kSword, 0, 0 }, bareL{ kSword + 1, 0, 0 };
    const HandPoison coatR{ kSword, kDamageMagicka, 1 }, coatL{ kSword + 1, kDamageMagicka, 1 };

    SUBCASE("the same scan: both coats, one drop of two")
    {
        Matcher m;
        m.Observe(0, bareR, bareL);
        m.Observe(500, coatR, coatL);
        m.OnDrop(500, kDamageMagicka, "inventory menu", 2);
        const auto picks = m.Take(500);
        REQUIRE(picks.size() == 1);
        CHECK_FALSE(picks[0].left);
        const auto notes = m.TakeNotes();
        REQUIRE(notes.size() == 1);
        CHECK_FALSE(notes[0].drop);
        CHECK(notes[0].left);
        // Nothing left waiting: a later drop of it is its own (unmatched) business.
        CHECK(m.Take(500 + Matcher::WINDOW_MS + 1).empty());
        CHECK(m.Idle());
    }
    SUBCASE("the next scan: the left coat and the second drop come 500 ms later")
    {
        Matcher m;
        m.Observe(0, bareR, bareL);
        m.Observe(500, coatR, bareL);
        m.OnDrop(500, kDamageMagicka, "inventory menu");
        CHECK(m.Take(500).size() == 1);
        m.NoteMenuOpen(1000);
        m.Observe(1000, coatR, coatL);
        m.OnDrop(1000, kDamageMagicka, "inventory menu");
        CHECK(m.Take(1000).empty());
        const auto notes = m.TakeNotes();
        REQUIRE(notes.size() == 2);
        CHECK(notes[0].left);
        CHECK(notes[1].drop);
        std::vector<std::uint32_t> unmatched;
        CHECK(m.Take(1000 + Matcher::WINDOW_MS + 1, &unmatched).empty());
        CHECK(unmatched.empty());
        CHECK(m.Idle());
    }
    SUBCASE("the next scan, the menu open long past the window: still the same pick")
    {
        Matcher m;
        m.Observe(0, bareR, bareL);
        m.Observe(500, coatR, bareL);
        m.OnDrop(500, kDamageMagicka, "inventory menu");
        CHECK(m.Take(500).size() == 1);
        for (std::int64_t t = 1000; t <= 6000; t += 500) m.NoteMenuOpen(t);   // a paused menu
        m.Observe(6000, coatR, coatL);
        m.OnDrop(6000, kDamageMagicka, "inventory menu");
        CHECK(m.Take(6000).empty());
        CHECK(m.TakeNotes().size() == 2);
    }
    SUBCASE("the left coat on the pick's scan, the second drop on the next")
    {
        Matcher m;
        m.Observe(0, bareR, bareL);
        m.Observe(500, coatR, coatL);
        m.OnDrop(500, kDamageMagicka, "inventory menu");
        CHECK(m.Take(500).size() == 1);
        m.OnDrop(1000, kDamageMagicka, "menu (just closed)");
        CHECK(m.Take(1000).empty());
        CHECK(m.TakeNotes().size() == 2);
        CHECK(m.Take(1000 + Matcher::WINDOW_MS + 1).empty());
        CHECK(m.Idle());
    }
    SUBCASE("a weapon swapped in on the picked hand and poisoned again is a new pick")
    {
        Matcher m;
        m.Observe(0, bareR, bareL);
        m.Observe(500, coatR, bareL);
        m.OnDrop(500, kDamageMagicka, "inventory menu");
        CHECK(m.Take(500).size() == 1);
        m.Observe(1000, HandPoison{ kBow, kDamageMagicka, 1 }, bareL);
        m.OnDrop(1000, kDamageMagicka, "inventory menu");
        CHECK(m.Take(1000).size() == 1);
        CHECK(m.TakeNotes().empty());
    }
    SUBCASE("a second drop with no other-hand coat is not folded in")
    {
        Matcher m;
        m.Observe(0, bareR, bareL);
        m.Observe(500, coatR, bareL);
        m.OnDrop(500, kDamageMagicka, "inventory menu");
        CHECK(m.Take(500).size() == 1);
        m.OnDrop(1000, kDamageMagicka, "inventory menu");
        std::vector<std::uint32_t> unmatched;
        CHECK(m.Take(1000 + Matcher::WINDOW_MS + 1, &unmatched).empty());
        CHECK(unmatched.size() == 1);   // no weapon took it: logged, not a pick
        CHECK(m.TakeNotes().empty());
    }
}

// A Huginn key's poison pressed within 2 s of the inventory closing: its
// drop confirms the key's selection (NoteOtherPick); Dual Wield Poisoning's
// second dose then passes the menu gate as "menu (just closed)".
TEST_CASE("menu poison: a Huginn key's poison and its second dose are not a menu pick")
{
    const HandPoison bareR{ kSword, 0, 0 }, bareL{ kSword + 1, 0, 0 };
    const HandPoison coatR{ kSword, kWeaknessFrost, 1 }, coatL{ kSword + 1, kWeaknessFrost, 1 };

    SUBCASE("the next scan")
    {
        Matcher m;
        m.Observe(0, bareR, bareL);
        m.Observe(500, coatR, bareL);
        m.NoteOtherPick(500, kWeaknessFrost);   // the key's drop confirmed the key
        CHECK(m.Take(500).empty());
        m.Observe(1000, coatR, coatL);
        m.OnDrop(1000, kWeaknessFrost, "menu (just closed)");
        CHECK(m.Take(1000).empty());
        CHECK(m.TakeNotes().size() == 2);
        std::vector<std::uint32_t> unmatched;
        CHECK(m.Take(1000 + Matcher::WINDOW_MS + 1, &unmatched).empty());
        CHECK(unmatched.empty());
        CHECK(m.Idle());
    }
    SUBCASE("the same scan: both coats, the key's drop of two")
    {
        Matcher m;
        m.Observe(0, bareR, bareL);
        m.Observe(500, coatR, coatL);
        m.NoteOtherPick(500, kWeaknessFrost, 2);
        CHECK(m.Take(500).empty());
        CHECK(m.TakeNotes().size() == 1);   // the left coat
        CHECK(m.Take(500 + Matcher::WINDOW_MS + 1).empty());
        CHECK(m.Idle());
    }
    SUBCASE("the same scan: both coats, the key's drop of one, the second dose a scan later")
    {
        Matcher m;
        m.Observe(0, bareR, bareL);
        m.Observe(500, coatR, coatL);
        m.NoteOtherPick(500, kWeaknessFrost, 1);
        m.OnDrop(1000, kWeaknessFrost, "menu (just closed)");
        CHECK(m.Take(1000).empty());
        CHECK(m.TakeNotes().size() == 2);
    }
}
