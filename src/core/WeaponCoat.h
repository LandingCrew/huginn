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
//
// A poison picked from a key or the wheel (0.24.73) counts as the coat until
// the game puts it on, for kApplyingHoldMs at most: the game took 1.3 s to coat
// the axe after a wheel pick (2026-12-19 13:17:08.8 -> 13:17:10.1), and a combat
// upsert put Poison of Silence on a key in between. A pick that never coats
// (LoreRim's bow takes none) holds the other poisons back for that long only.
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

    /// How long a picked poison counts as the coat before the game shows it.
    inline constexpr double kApplyingHoldMs = 3000.0;

    /// A poison the player picked (a key, the wheel) that the weapon may not
    /// carry yet: its form and when it was picked (a steady clock, ms).
    struct Applying
    {
        std::uint32_t poison = 0;   // 0 = none
        double pickedMs = 0.0;
    };

    /// Is the pick still counted as the coat at `nowMs`?
    [[nodiscard]] constexpr bool ApplyingLive(const Applying& a, double nowMs) noexcept
    {
        const double age = nowMs - a.pickedMs;
        return a.poison != 0 && age >= 0.0 && age < kApplyingHoldMs;
    }

    /// The coat the weapon_poisoned filter reads: the weapon's own (`coat`
    /// from TargetCoat), else a poison just picked while a hand holds a weapon
    /// that takes one.
    [[nodiscard]] constexpr std::uint32_t EffectiveCoat(std::uint32_t coat, const Hand& right, const Hand& left,
                                                        const Applying& a, double nowMs) noexcept
    {
        if (coat != 0) return coat;
        if (!TakesPoison(right) && !TakesPoison(left)) return 0;
        return ApplyingLive(a, nowMs) ? a.poison : 0;
    }

    /// Drop this poison: the target weapon carries another one (`coat` from
    /// TargetCoat). The coat's own poison is kept for the reapply.
    [[nodiscard]] constexpr bool OtherThanCoat(std::uint32_t poison, std::uint32_t coat) noexcept
    {
        return coat != 0 && poison != coat;
    }
}
