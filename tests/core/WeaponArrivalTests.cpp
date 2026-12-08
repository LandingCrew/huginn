// Host tests for src/core/WeaponArrival.h.

#include "core/WeaponArrival.h"

#include <doctest/doctest.h>

using namespace Huginn::Core::WeaponArrival;

namespace
{
    constexpr ContainerChangeInput Arriving()
    {
        ContainerChangeInput in;
        in.isWeapon = true;
        in.itemCount = 1;
        in.toPlayer = true;
        in.extraReadable = true;
        return in;
    }
}

TEST_CASE("weapon arrival: a weapon reaching the player asks for the arrival reconcile")
{
    // The Nordic Sword picked up (2026-12-07): unknown to the registry until
    // the 30 s reconcile without this.
    CHECK(ClassifyWeaponContainerChange(Arriving()) == Ask::Arrival);

    auto many = Arriving();
    many.itemCount = 12;   // a stack from a merchant: still one ask
    CHECK(ClassifyWeaponContainerChange(many) == Ask::Arrival);
}

TEST_CASE("weapon arrival: a weapon leaving the player is a departure, ungated as before")
{
    ContainerChangeInput in;
    in.isWeapon = true;
    in.itemCount = 1;
    in.fromPlayer = true;
    in.extraReadable = false;   // a departure never waited on the load window
    CHECK(ClassifyWeaponContainerChange(in) == Ask::Departure);
    in.extraReadable = true;
    CHECK(ClassifyWeaponContainerChange(in) == Ask::Departure);
}

TEST_CASE("weapon arrival: ammo, other forms, empty counts and other containers ask nothing")
{
    auto ammo = Arriving();
    ammo.isWeapon = false;      // arrows picked up stay on RefreshCharges' 2 Hz count
    CHECK(ClassifyWeaponContainerChange(ammo) == Ask::None);

    auto ammoOut = ammo;
    ammoOut.toPlayer = false;
    ammoOut.fromPlayer = true;  // arrows fired or dropped: no reconcile per shot
    CHECK(ClassifyWeaponContainerChange(ammoOut) == Ask::None);

    auto zero = Arriving();
    zero.itemCount = 0;
    CHECK(ClassifyWeaponContainerChange(zero) == Ask::None);
    zero.itemCount = -1;
    CHECK(ClassifyWeaponContainerChange(zero) == Ask::None);

    auto elsewhere = Arriving();
    elsewhere.toPlayer = false; // a chest to a follower: not the player's
    CHECK(ClassifyWeaponContainerChange(elsewhere) == Ask::None);
}

TEST_CASE("weapon arrival: none during a load or the post-load window")
{
    // The load's own weapon pass and the primed reconcile read the inventory.
    auto loading = Arriving();
    loading.extraReadable = false;
    CHECK(ClassifyWeaponContainerChange(loading) == Ask::None);
}

TEST_CASE("weapon arrival: the reconcile runs on the next tick unless one ran inside the spacing")
{
    CHECK_FALSE(ArrivalReconcileDue(false, 30000));            // nothing arrived
    CHECK(ArrivalReconcileDue(true, 30000));                   // the usual case: the next tick
    CHECK(ArrivalReconcileDue(true, kArrivalSpacingMs));       // exactly at the spacing
    CHECK_FALSE(ArrivalReconcileDue(true, kArrivalSpacingMs - 1));
    CHECK_FALSE(ArrivalReconcileDue(true, 0));                 // a reconcile this very tick read it
    CHECK(kArrivalSpacingMs <= 500);                           // inside the item scan's freshness
}

TEST_CASE("weapon arrival: a drip of arrivals folds into one reconcile per spacing")
{
    // A script adding a weapon every 100 ms for a second: the flag is set
    // each time, and the loop (100 ms ticks) runs a reconcile only when the
    // spacing since the last one has passed.
    bool pending = false;
    std::int64_t lastRun = -100000;
    int reconciles = 0;
    for (std::int64_t t = 0; t <= 1000; t += 100) {
        pending = true;   // an arrival before this tick
        if (ArrivalReconcileDue(pending, t - lastRun)) {
            pending = false;
            lastRun = t;
            ++reconciles;
        }
    }
    CHECK(reconciles == 3);   // t = 0, 500, 1000
    CHECK_FALSE(pending);
}
