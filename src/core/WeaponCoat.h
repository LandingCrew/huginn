#pragma once
// =============================================================================
// WEAPON COAT -- a poison while the blade already carries one (0.24.71)
// =============================================================================
// A poison goes on one weapon, and a second poison on a coated weapon only
// replaces the first (the game asks before it does). So while the weapon a
// poison would go on still carries a coat with charges left, every other
// poison answers nothing; the coat's own poison stays, ready for the reapply
// when the charges run out. The user, 2026-12-16: Oil of Frost applied, then
// five poisons took keys in the next 30 s of the fight and all eight keys
// showed a poison or an oil.
//
// The weapon a poison goes on: the right hand's weapon, or the left hand's
// when the right holds none (a bow is a right-hand weapon). A staff takes no
// poison. LoreRim's Dual Wield Poisoning coats the left weapon too, with the
// same poison, after the right one: the right hand still decides.
//
// The coat is ExtraPoison on the hand's worn stack, which the inventory shows
// the player (fair to read). Pure: standard library only (src/core/README.md).
// =============================================================================

#include <cstdint>

namespace Huginn::Core::WeaponCoat
{
    /// One hand, as the equipment poll reads it.
    struct Hand
    {
        std::uint32_t weapon = 0;   // the weapon's form in this hand, 0 = none (a spell, a shield, empty)
        bool staff = false;         // the weapon is a staff (takes no poison)
        std::uint32_t poison = 0;   // the coat's poison form, 0 = none
        std::uint32_t charges = 0;  // the coat's charges left
    };

    /// Can a poison go on this hand's weapon?
    [[nodiscard]] constexpr bool TakesPoison(const Hand& h) noexcept { return h.weapon != 0 && !h.staff; }

    /// The poison coating the weapon a new poison would go on (the right
    /// hand's, else the left's), 0 when that weapon is bare, its coat has no
    /// charges left, or no hand holds a weapon that takes poison.
    [[nodiscard]] constexpr std::uint32_t TargetCoat(const Hand& right, const Hand& left) noexcept
    {
        const Hand& target = TakesPoison(right) ? right : left;
        if (!TakesPoison(target) || target.poison == 0 || target.charges == 0) return 0;
        return target.poison;
    }

    /// Drop this poison: the target weapon carries another one (`coat` from
    /// TargetCoat). The coat's own poison is kept for the reapply.
    [[nodiscard]] constexpr bool OtherThanCoat(std::uint32_t poison, std::uint32_t coat) noexcept
    {
        return coat != 0 && poison != coat;
    }
}
