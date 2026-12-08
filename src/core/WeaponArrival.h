#pragma once

#include <cstdint>

// =============================================================================
// WEAPON ARRIVAL - a weapon entering or leaving the player asks for a reconcile
// =============================================================================
// The weapon registry reads the inventory on its 30 s reconcile; between two of
// them a weapon the player just picked up is unknown to it, so nothing can
// recommend it and its first pick from the inventory menu is logged as a
// reach-in for something Huginn could not have known ('Nordic Sword' 0401CDB1,
// 2026-12-07: equipped 19:49:53 `filtered_by=not-gathered`, added by the
// reconcile at 19:50:10). WeaponDepartureListener already asked for the
// reconcile when a weapon LEFT the player; 0.24.62 asks for it when one
// ARRIVES too (picked up, looted, bought, taken from a container, crafted).
//
// What a TESContainerChangedEvent asks for (ClassifyWeaponContainerChange):
//   - a weapon leaving the player: a departure, as before (ungated: the
//     reconcile is what stops a key offering a weapon that is gone);
//   - a weapon arriving at the player: an arrival, only while the inventory's
//     extra data may be read (SelectionLogV3::IsInventoryExtraReadable: no load
//     under way, past the post-load window). During a load and the 500 ms
//     after it the load's own weapon pass and the primed reconcile
//     (Main.cpp, due WEAPON_RECONCILE_RETRY_MS after the load) read the
//     inventory anyway;
//   - anything else, ammo included, nothing. Ammo stays on RefreshCharges'
//     2 Hz count: an arrow picked up must not buy an inventory walk.
//
// When an arrival runs (ArrivalReconcileDue): on the first update tick after
// it, unless a weapon reconcile of any kind ran less than kArrivalSpacingMs
// ago; then on the first tick past that. The request is one flag, so
// everything that arrives before the tick takes it -- a Take All, which fires
// its events in one main-thread call -- is one reconcile; the spacing folds a
// slower drip (a script adding items over several frames) into one per
// kArrivalSpacingMs. The item and scroll registries' delta scan sees a new
// stack within 500 ms; the spacing keeps weapons inside the same bound.
// =============================================================================
namespace Huginn::Core::WeaponArrival
{
    /// At most one arrival reconcile per this many ms (any weapon reconcile
    /// counts as the last one).
    inline constexpr std::int64_t kArrivalSpacingMs = 500;

    enum class Ask : std::uint8_t
    {
        None,        ///< nothing to do
        Departure,   ///< a weapon left the player: reconcile on the next tick
        Arrival,     ///< a weapon reached the player: reconcile when ArrivalReconcileDue
    };

    struct ContainerChangeInput
    {
        bool isWeapon = false;        ///< the event's base object is a WEAP (not ammo)
        std::int32_t itemCount = 0;   ///< the event's count
        bool fromPlayer = false;      ///< oldContainer == the player
        bool toPlayer = false;        ///< newContainer == the player
        bool extraReadable = false;   ///< SelectionLogV3::IsInventoryExtraReadable()
    };

    [[nodiscard]] constexpr Ask ClassifyWeaponContainerChange(const ContainerChangeInput& in) noexcept
    {
        if (!in.isWeapon || in.itemCount <= 0) {
            return Ask::None;
        }
        if (in.fromPlayer) {
            return Ask::Departure;
        }
        if (in.toPlayer && in.extraReadable) {
            return Ask::Arrival;
        }
        return Ask::None;
    }

    /// An arrival is pending: run the reconcile on this tick? `msSinceLastReconcile`
    /// is the time since the weapon registry last reconciled, for any reason.
    [[nodiscard]] constexpr bool ArrivalReconcileDue(bool arrivalPending, std::int64_t msSinceLastReconcile) noexcept
    {
        return arrivalPending && msSinceLastReconcile >= kArrivalSpacingMs;
    }
}
