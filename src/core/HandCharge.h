#pragma once

// =============================================================================
// HAND CHARGE -- the charge of the weapon in hand, settled after an equip (0.24.47)
// =============================================================================
// The hand's charge actor value (kRightItemCharge) is what the game's HUD
// reads, and the readers use it while a weapon stays in hand. (0.24.45 chose
// it believing the stack's ExtraCharge lags casts in hand; the logs of
// 2026-12-01 did not bear that out -- below.) The actor value itself lags an
// equip. 2026-12-01 08:14:21: a full Staff of Open Apprentice Lock
// equipped into an empty hand read 0 at the first poll 50 ms later, so the
// WeaponCharge override put a soul gem on key 6 with "Low Charge" and the
// weapon_charge_deficit need started an episode; the override's latch held
// it 2 s, until the value read 0.93.
//
// So after the hand's weapon changes, an actor value of 0 is not believed
// until it has read above 0 once, or kSettleCapSec has passed. Until then the
// charge is the stack's ExtraCharge, or full when the stack has none (a weapon
// never used is full, as WeaponRegistry and the selection log read it). An
// actor value above 0 is always believed.
//
// The stand-in is right: the game keeps a used weapon's charge in its item
// record (the stack's ExtraCharge), current both in hand and after it leaves
// the hand. Seen 2026-12-01 in the selection log, which reads each stack's
// ExtraCharge (SelectionLogV3 ReadCharge): a Staff of Open Novice Lock's
// record read 0.007 while it was drained in hand (11:29:32), and another
// copy's read 0.91 in hand (12:57:02) and 0.9097 a minute after it left the
// hand (12:58:08). Before its first use a weapon has no ExtraCharge, and
// full is right. StateManager_Equipment logs both numbers when a doubt ends.
//
// Two readers apply the same rule, each with its own state (0.24.48):
// StateManager_Equipment (the Low Charge prompt and the need; 100 ms polls,
// right hand) and WeaponRegistry::RefreshCharges (the charge the unlock
// filter's StaffCanCast reads; 2 Hz, both hands). They poll at different
// times, so for a moment after an equip they can disagree.
//
// Keyed on the form: a swap between two copies of one form is not doubted
// by StateManager (it sees no change), nor is a carried-over nonzero value.
// WeaponRegistry also starts over when the stack changes, so it does doubt
// a swap between copies.
// `now` is the game clock (DropAheadProbe::GameSeconds) in both readers: it
// stands still while the game is paused, so an equip in the inventory menu
// is still doubted when the menu closes.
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
        float stackUsed = -1.0f;  // the last stack charge read while doubted, points (-1 none)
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
        if (s.open && stackCharge) {
            s.stackUsed = *stackCharge;
        }
        const float points = s.open ? stackCharge.value_or(capacity) : actorValue;
        return std::clamp(points / capacity, 0.0f, 1.0f);
    }
}
