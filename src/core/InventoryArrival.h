#pragma once

#include <cstddef>
#include <cstdint>

// =============================================================================
// INVENTORY ARRIVAL - a form reaching the player is registered at once
// =============================================================================
// The registries learn about a form the player did not carry before only on
// their 30 s reconciles. The 500 ms delta scans (ItemRegistry / ScrollRegistry
// RefreshCountsFromScan, WeaponRegistry::RefreshCharges' ammo pass) walk only
// the forms already tracked: they follow a known form's count, never add one.
// So a weapon, potion, poison, food, soul gem or scroll picked up could not be
// recommended for up to 30 s, and its first pick from the inventory menu was
// logged as a reach-in for something Huginn could not have known ('Nordic
// Sword' 0401CDB1, 2026-12-07: equipped 19:49:53 `filtered_by=not-gathered`,
// added by the reconcile at 19:50:10).
//
// WeaponDepartureListener sinks TESContainerChangedEvent. What an event asks
// for (ClassifyContainerChange):
//   - a weapon leaving the player: the weapon reconcile on the next tick, as
//     before (it stops a key offering a weapon that is gone);
//   - a weapon reaching the player (picked up, looted, bought, taken,
//     crafted): the weapon reconcile (PlanWeaponTick);
//   - ammo of a type the registry does not track reaching the player: the
//     same weapon reconcile, which is the only pass that adds an ammo type
//     (its count is base container + delta, read there). A tracked type asks
//     nothing -- RefreshCharges follows its count at 2 Hz -- so arrows picked
//     up cost one reconcile per NEW type, never one per arrow; nor does any
//     type while the registry is full (MAX_TRACKED_AMMO: the reconcile could
//     not add it); ammo leaving asks nothing (RefreshCharges reports a type
//     that runs out);
//   - an alchemy item (potion, poison, food) or soul gem, or a scroll,
//     reaching the player: the next delta scan of that registry also
//     registers the forms it finds untracked (PlanDeltaScan,
//     RegisterUntracked; adds only -- removals stay with the 30 s reconcile,
//     which run off its cycle would swallow a consumption the scan has not
//     reported yet);
//   - all of these, departures included (0.24.62), only while the
//     inventory's extra data may be read (SelectionLogV3::
//     IsInventoryExtraReadable: no load under way, past the post-load
//     window). A load rebuilds or reconciles the item and scroll registries,
//     and its weapon pass and the primed reconcile read the weapons -- what
//     arrived or left in the window included. A weapon request inside the
//     window would run a degraded reconcile there whose timer stamp cancels
//     the primed retry. Every flag is also cleared at kPreLoadGame, so one set
//     before a load cannot do the same.
//
// Armour (0.24.64) goes through apparel/ApparelWornListener instead: a piece
// reaching the player asks for the apparel reconcile under the same guard and
// spacing (ArrivalDue); one leaving asks for it on the next tick, as before.
//
// When: on the first update tick after the request, unless the same pass ran
// less than kArrivalSpacingMs ago; then on the first tick past that. Each
// request is one flag per registry, so everything that arrives before the
// tick takes it -- a Take All, which fires its events in one main-thread
// call -- is one pass; the spacing folds a slower drip (a script adding items
// over several frames) into one per kArrivalSpacingMs. For items and scrolls
// the spacing equals the delta scan's own 500 ms interval, so an arrival adds
// no inventory walk: it tells the scan that is due anyway to register.
// =============================================================================
namespace Huginn::Core::InventoryArrival
{
    /// At most one arrival pass per this many ms. Measured from the pass's
    /// timer stamp, which the load and EquipManager primes move backwards --
    /// so an arrival can only run sooner than this, never later.
    inline constexpr std::int64_t kArrivalSpacingMs = 500;

    enum class Kind : std::uint8_t
    {
        Other,    ///< not a form any registry tracks from the inventory
        Weapon,   ///< WEAP
        Ammo,     ///< AMMO
        Item,     ///< ALCH (potion, poison, food) or SLGM: the item registry
        Scroll,   ///< SCRL: the scroll registry
    };

    enum class Ask : std::uint8_t
    {
        None,
        WeaponDeparture,   ///< WeaponRegistry::RequestReconcile
        WeaponArrival,     ///< WeaponRegistry::RequestArrivalReconcile
        ItemArrival,       ///< ItemRegistry::RequestArrivalScan
        ScrollArrival,     ///< ScrollRegistry::RequestArrivalScan
    };

    struct ContainerChangeInput
    {
        Kind kind = Kind::Other;
        std::int32_t itemCount = 0;   ///< the event's count
        bool fromPlayer = false;      ///< oldContainer == the player
        bool toPlayer = false;        ///< newContainer == the player
        bool extraReadable = false;   ///< SelectionLogV3::IsInventoryExtraReadable()
        bool ammoTracked = false;     ///< Kind::Ammo: the weapon registry holds the type
        bool ammoFull = false;        ///< Kind::Ammo: the registry holds MAX_TRACKED_AMMO types
    };

    [[nodiscard]] constexpr Ask ClassifyContainerChange(const ContainerChangeInput& in) noexcept
    {
        if (in.kind == Kind::Other || in.itemCount <= 0 || !in.extraReadable) {
            return Ask::None;
        }
        if (in.fromPlayer) {
            return in.kind == Kind::Weapon ? Ask::WeaponDeparture : Ask::None;
        }
        if (!in.toPlayer) {
            return Ask::None;
        }
        switch (in.kind) {
        case Kind::Weapon: return Ask::WeaponArrival;
        case Kind::Ammo:   return in.ammoTracked || in.ammoFull ? Ask::None : Ask::WeaponArrival;
        case Kind::Item:   return Ask::ItemArrival;
        case Kind::Scroll: return Ask::ScrollArrival;
        default:           return Ask::None;
        }
    }

    /// An arrival is pending: may its pass run on this tick?
    [[nodiscard]] constexpr bool ArrivalDue(bool arrivalPending, std::int64_t msSincePass) noexcept
    {
        return arrivalPending && msSincePass >= kArrivalSpacingMs;
    }

    // ---- The update loop's weapon block (UpdateLoop.cpp MaintainRegistries) ----

    struct WeaponTickInput
    {
        bool departureRequested = false;    ///< WeaponRegistry::TakeReconcileRequest() (already taken)
        bool arrivalPending = false;        ///< WeaponRegistry::ArrivalRequested() (peeked)
        std::int64_t msSinceReconcile = 0;  ///< since weaponReconcile's stamp
        bool intervalDue = false;           ///< the 30 s timer
    };

    struct WeaponTickPlan
    {
        bool reconcile = false;     ///< run ReconcileWeapons this tick
        bool takeArrival = false;   ///< take the arrival flag, BEFORE the scan
    };

    /// Any reconcile reads what arrived, so any reconcile takes the arrival
    /// flag -- before its scan, so an arrival during the scan asks again. A
    /// spacing-blocked arrival keeps its flag for a later tick.
    [[nodiscard]] constexpr WeaponTickPlan PlanWeaponTick(const WeaponTickInput& in) noexcept
    {
        const bool reconcile = in.departureRequested || in.intervalDue ||
                               ArrivalDue(in.arrivalPending, in.msSinceReconcile);
        return { reconcile, reconcile };
    }

    // ---- The update loop's item / scroll delta scan ----

    struct ScanTickPlan
    {
        bool scan = false;          ///< run the delta scan this tick
        bool takeArrival = false;   ///< take the arrival flag, BEFORE the scan; what the take
                                    ///< returns says whether the scan registers untracked forms
    };

    /// `intervalDue` is the scan's own 500 ms timer; an arrival runs the scan
    /// past the spacing too (the same tick while the interval equals it). Any
    /// scan takes the flag, as any weapon reconcile does.
    [[nodiscard]] constexpr ScanTickPlan PlanDeltaScan(bool intervalDue, bool arrivalPending,
                                                       std::int64_t msSinceScan) noexcept
    {
        const bool scan = intervalDue || ArrivalDue(arrivalPending, msSinceScan);
        return { scan, scan };
    }

    // ---- Registering what a scan found untracked (item / scroll registries) ----

    enum class AddStop : std::uint8_t
    {
        Done,   ///< every untracked form was offered to `add`
        Full,   ///< stopped: the registry holds `cap` entries
    };

    /// The adds of a registering delta scan (and the item reconcile's): every
    /// scanned form `skip` does not rule out (null, or already tracked) is
    /// passed to `add`, in scan order, while the registry has room. `size()`
    /// is read before each add -- `add` may decline a form (a registry's own
    /// checks), so the count is the registry's, not a tally here.
    template <class Range, class Skip, class Size, class Add>
    constexpr AddStop RegisterUntracked(const Range& scanned, Skip&& skip, Size&& size, std::size_t cap, Add&& add)
    {
        for (const auto& s : scanned) {
            if (skip(s)) continue;
            if (size() >= cap) return AddStop::Full;
            add(s);
        }
        return AddStop::Done;
    }

    /// A full registry's warning, once per time it fills: a registering scan
    /// can run twice a second, and "log transitions, not ticks". Call after
    /// each pass that adds: `atCapacity` = the registry holds `cap` entries
    /// now, `blocked` = the pass stopped for it (AddStop::Full). Re-arms once
    /// the registry has room again (the 30 s reconcile pruned it).
    struct CapacityLatch
    {
        bool warned = false;

        [[nodiscard]] constexpr bool ShouldWarn(bool atCapacity, bool blocked) noexcept
        {
            if (!atCapacity) {
                warned = false;
                return false;
            }
            if (!blocked || warned) return false;
            warned = true;
            return true;
        }
    };
}
