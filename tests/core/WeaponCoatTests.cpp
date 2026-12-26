// core/WeaponCoat.h (0.24.71): which weapon a poison goes on, its coat, and
// the weapon_poisoned filter's rule (every other poison dropped, the coat's
// own kept for the reapply).

#include "core/FilterReason.h"
#include "core/WeaponCoat.h"

#include <doctest/doctest.h>

#include <ostream>   // doctest prints a std::string_view

using namespace Huginn::Core;
namespace WC = Huginn::Core::WeaponCoat;

namespace
{
    constexpr std::uint32_t kSword = 0x00012EB7;
    constexpr std::uint32_t kDagger = 0x0001397E;
    constexpr std::uint32_t kBow = 0xFE6E8001;
    constexpr std::uint32_t kStaff = 0x00029B78;
    constexpr std::uint32_t kOilOfFrost = 0xFE625808;
    constexpr std::uint32_t kOilOfShock = 0xFE625809;
    constexpr std::uint32_t kVenom = 0x000E41B8;

    constexpr WC::Hand Weapon(std::uint32_t w, std::uint32_t poison = 0, std::uint32_t charges = 0)
    {
        return WC::Hand{ .weapon = w, .staff = false, .poison = poison, .charges = charges };
    }
    constexpr WC::Hand Staff(std::uint32_t poison = 0, std::uint32_t charges = 0)
    {
        return WC::Hand{ .weapon = kStaff, .staff = true, .poison = poison, .charges = charges };
    }
    constexpr WC::Hand Empty() { return WC::Hand{}; }   // a spell, a shield, a torch or nothing
}

TEST_CASE("weapon coat: the right hand's weapon takes the poison, else the left's")
{
    // the right hand coated: its coat, whatever the left carries
    CHECK(WC::TargetCoat(Weapon(kSword, kOilOfFrost, 3), Empty()) == kOilOfFrost);
    CHECK(WC::TargetCoat(Weapon(kSword, kOilOfFrost, 3), Weapon(kDagger, kVenom, 5)) == kOilOfFrost);
    // a bow is a right-hand weapon
    CHECK(WC::TargetCoat(Weapon(kBow, kVenom, 1), Empty()) == kVenom);
    // the right hand bare: no coat, even with the left one coated (a poison goes on the right)
    CHECK(WC::TargetCoat(Weapon(kSword), Weapon(kDagger, kVenom, 5)) == 0);
    // no weapon in the right hand (a spell): the left hand's weapon
    CHECK(WC::TargetCoat(Empty(), Weapon(kDagger, kVenom, 5)) == kVenom);
    CHECK(WC::TargetCoat(Empty(), Weapon(kDagger)) == 0);
    // a staff takes no poison: the other hand decides
    CHECK(WC::TargetCoat(Staff(), Weapon(kDagger, kVenom, 5)) == kVenom);
    CHECK(WC::TargetCoat(Staff(), Empty()) == 0);
    CHECK_FALSE(WC::TakesPoison(Staff()));
    CHECK_FALSE(WC::TakesPoison(Empty()));
    CHECK(WC::TakesPoison(Weapon(kBow)));
    // no weapon at all
    CHECK(WC::TargetCoat(Empty(), Empty()) == 0);
}

TEST_CASE("weapon coat: a coat with no charges left is no coat")
{
    CHECK(WC::TargetCoat(Weapon(kSword, kOilOfFrost, 0), Empty()) == 0);
    CHECK(WC::TargetCoat(Weapon(kSword, kOilOfFrost, 1), Empty()) == kOilOfFrost);
    CHECK(WC::TargetCoat(Empty(), Weapon(kDagger, kVenom, 0)) == 0);
}

TEST_CASE("weapon coat: every other poison is dropped, the coat's own kept for the reapply")
{
    // the 2026-12-16 fight: Oil of Frost on the blade
    const auto coat = WC::TargetCoat(Weapon(kSword, kOilOfFrost, 2), Empty());
    CHECK(WC::OtherThanCoat(kOilOfShock, coat));
    CHECK(WC::OtherThanCoat(kVenom, coat));
    CHECK_FALSE(WC::OtherThanCoat(kOilOfFrost, coat));
    // no coat: no poison dropped
    CHECK_FALSE(WC::OtherThanCoat(kOilOfShock, 0));
    CHECK_FALSE(WC::OtherThanCoat(kOilOfFrost, 0));
    // the charges run out: every poison back
    const auto spent = WC::TargetCoat(Weapon(kSword, kOilOfFrost, 0), Empty());
    CHECK_FALSE(WC::OtherThanCoat(kOilOfShock, spent));
}

TEST_CASE("weapon coat: the filter reason frees a combat key and is appended last")
{
    using Filter::Reason;
    CHECK(static_cast<int>(Reason::weapon_poisoned) == 24);
    CHECK(Filter::ReasonName(Reason::weapon_poisoned) == "weapon_poisoned");
    CHECK(Filter::FreesCombatKey(Reason::weapon_poisoned));
    CHECK_FALSE(Filter::IsActiveBuff(Reason::weapon_poisoned));
}

TEST_CASE("weapon coat: a poison picked counts as the coat until the game puts it on (0.24.73)")
{
    const WC::Applying picked{ kVenom, 1000.0 };
    // 2026-12-19 13:17:08.8: the wheel pick; the axe shows no coat yet
    CHECK(WC::EffectiveCoat(0, Weapon(kSword), Empty(), picked, 1000.0) == kVenom);
    CHECK(WC::EffectiveCoat(0, Weapon(kSword), Empty(), picked, 1000.0 + 1300.0) == kVenom);
    // the other poisons are dropped meanwhile, the picked one kept
    const auto coat = WC::EffectiveCoat(0, Weapon(kSword), Empty(), picked, 1500.0);
    CHECK(WC::OtherThanCoat(kOilOfFrost, coat));
    CHECK_FALSE(WC::OtherThanCoat(kVenom, coat));
    // the hold runs out: a pick that never coats holds nothing back after it
    CHECK(WC::EffectiveCoat(0, Weapon(kSword), Empty(), picked, 1000.0 + WC::kApplyingHoldMs) == 0);
    CHECK_FALSE(WC::ApplyingLive(picked, 1000.0 + WC::kApplyingHoldMs));
    CHECK(WC::ApplyingLive(picked, 1000.0 + WC::kApplyingHoldMs - 1.0));
    CHECK_FALSE(WC::ApplyingLive(picked, 999.0));                       // a clock behind the pick
    // the weapon's own coat wins: a second poison on a coated weapon only asks to replace it
    CHECK(WC::EffectiveCoat(kOilOfFrost, Weapon(kSword, kOilOfFrost, 2), Empty(), picked, 1500.0) == kOilOfFrost);
    // no weapon that takes poison in either hand: the game puts it nowhere
    CHECK(WC::EffectiveCoat(0, Staff(), Empty(), picked, 1500.0) == 0);
    CHECK(WC::EffectiveCoat(0, Empty(), Empty(), picked, 1500.0) == 0);
    // the left hand's weapon takes it when the right holds none
    CHECK(WC::EffectiveCoat(0, Empty(), Weapon(kDagger), picked, 1500.0) == kVenom);
    // nothing picked
    CHECK(WC::EffectiveCoat(0, Weapon(kSword), Empty(), WC::Applying{}, 1500.0) == 0);
}
