#pragma once

// =============================================================================
// HAND CHARGE -- the charge of the weapon in hand, settled after an equip (0.24.47)
// =============================================================================
// The hand's charge actor value (kRightItemCharge) is what the game's HUD
// reads, and it is the right source while a weapon stays in hand: the stack's
// ExtraCharge is written lazily and lags casts. But the actor value itself
// lags an equip. 2026-12-01 08:14:21: a full Staff of Open Apprentice Lock
// equipped into an empty hand read 0 at the first poll 50 ms later, so the
// WeaponCharge override put a soul gem on key 6 with "Low Charge" and the
// weapon_charge_deficit need started an episode; the override's latch held
// it 2 s, until the value read 0.93.
//
// So after the hand's weapon changes, an actor value of 0 is not believed
// until it has read above 0 once, or kSettleCapSec has passed. Until then the
// charge is the stack's: its ExtraCharge, which the game wrote when the weapon
// left a hand (and the actor value starts from), or full when the stack has
// none (a weapon never used is full). A weapon that really is empty still reads
// 0 at once: its stack holds 0. An actor value above 0 is always believed.
//
// Pure: standard library only (src/core/README.md).
// =============================================================================

#include <algorithm>
#include <cstdint>
#include <optional>

namespace Huginn::Core::Charge
{
    /// The longest an actor value of 0 is doubted after an equip, seconds.
    inline constexpr double kSettleCapSec = 3.0;

    /// One hand's settle state, kept between polls.
    struct HandSettle
    {
        std::uint32_t form = 0;   // the weapon last seen in the hand (0 = none)
        double since = 0.0;       // when it came into the hand, seconds
        bool open = false;        // the actor value is still doubted
    };

    /// The charge fraction (0..1) of the weapon in a hand.
    /// form: the hand's weapon (0 = none or not enchanted: resets, returns 1).
    /// capacity: its charge capacity, points (<= 0: no charge, returns 1).
    /// actorValue: the hand's charge actor value, points.
    /// stackCharge: the worn stack's ExtraCharge, points; nullopt when the
    /// stack has none or could not be read.
    [[nodiscard]] inline float HandChargeFraction(HandSettle& s, std::uint32_t form, double now,
        float capacity, float actorValue, std::optional<float> stackCharge) noexcept
    {
        if (form == 0 || !(capacity > 0.0f)) {
            s = {};
            return 1.0f;
        }
        if (form != s.form) {
            s = { form, now, true };
        }
        if (s.open && (actorValue > 0.0f || now - s.since >= kSettleCapSec)) {
            s.open = false;
        }
        const float points = s.open ? stackCharge.value_or(capacity) : actorValue;
        return std::clamp(points / capacity, 0.0f, 1.0f);
    }
}
