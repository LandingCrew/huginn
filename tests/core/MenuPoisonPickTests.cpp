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
    CHECK(MP::JudgeDrop("inventory menu", false) == DropVerdict::Candidate);
    CHECK(MP::JudgeDrop("favorites menu", false) == DropVerdict::Candidate);
    CHECK(MP::JudgeDrop("menu (just closed)", false) == DropVerdict::Candidate);

    CHECK(MP::JudgeDrop("", false) == DropVerdict::NoMenu);                  // a script, an auto-poison mod
    CHECK(MP::JudgeDrop("magic menu", false) == DropVerdict::OtherInput);
    CHECK(MP::JudgeDrop("vanilla hotkey", false) == DropVerdict::OtherInput);
    CHECK(MP::JudgeDrop("own wheel", false) == DropVerdict::OtherInput);
    CHECK(MP::JudgeDrop("Wheeler wheel", false) == DropVerdict::OtherInput);

    // Sold, stored or given: barter, container or gift menu over the inventory.
    CHECK(MP::JudgeDrop("inventory menu", true) == DropVerdict::TransferMenu);
    CHECK(MP::JudgeDrop("menu (just closed)", true) == DropVerdict::TransferMenu);
    CHECK(MP::JudgeDrop("", true) == DropVerdict::TransferMenu);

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
    CHECK(m.Idle());

    // Once: the coat staying on the bow is not a second application.
    m.Observe(1000, HandPoison{ kBow, kWeaknessFrost, 1 }, HandPoison{});
    CHECK(m.Take(1000).empty());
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
