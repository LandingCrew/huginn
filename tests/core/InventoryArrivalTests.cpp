// Host tests for src/core/InventoryArrival.h.

#include "core/InventoryArrival.h"

#include <doctest/doctest.h>

using namespace Huginn::Core::InventoryArrival;

namespace
{
    constexpr ContainerChangeInput Arriving(Kind kind)
    {
        ContainerChangeInput in;
        in.kind = kind;
        in.itemCount = 1;
        in.toPlayer = true;
        in.extraReadable = true;
        return in;
    }

    constexpr ContainerChangeInput Leaving(Kind kind)
    {
        ContainerChangeInput in;
        in.kind = kind;
        in.itemCount = 1;
        in.fromPlayer = true;
        return in;
    }

    // The update loop's weapon block, one tick: the departure flag is taken
    // first, then PlanWeaponTick decides; the arrival flag is taken when the
    // plan says so. What the tests drive is the plan, not a copy of it.
    struct WeaponFlags
    {
        bool departure = false;
        bool arrival = false;
        std::int64_t lastStamp = -100000;   // weaponReconcile.lastRun
        int reconciles = 0;

        void Tick(std::int64_t now, std::int64_t intervalMs = 30000)
        {
            const bool departureTaken = departure;
            departure = false;
            const auto plan = PlanWeaponTick({ departureTaken, arrival, now - lastStamp,
                                               now - lastStamp >= intervalMs });
            if (plan.takeArrival) arrival = false;
            if (plan.reconcile) {
                ++reconciles;
                lastStamp = now;
            }
        }
    };

    // The delta scan, one tick (item or scroll registry).
    struct ScanFlags
    {
        bool arrival = false;
        std::int64_t lastStamp = -100000;
        int scans = 0;
        int registering = 0;

        void Tick(std::int64_t now, std::int64_t intervalMs = 500)
        {
            const auto plan = PlanDeltaScan(now - lastStamp >= intervalMs, arrival, now - lastStamp);
            bool registerNew = false;
            if (plan.takeArrival) {
                registerNew = arrival;
                arrival = false;
            }
            if (plan.scan) {
                ++scans;
                registering += registerNew ? 1 : 0;
                lastStamp = now;
            }
        }
    };
}

TEST_CASE("inventory arrival: what reaches the player asks its registry")
{
    // The Nordic Sword picked up (2026-12-07).
    CHECK(ClassifyContainerChange(Arriving(Kind::Weapon)) == Ask::WeaponArrival);
    CHECK(ClassifyContainerChange(Arriving(Kind::Item)) == Ask::ItemArrival);
    CHECK(ClassifyContainerChange(Arriving(Kind::Scroll)) == Ask::ScrollArrival);

    auto many = Arriving(Kind::Weapon);
    many.itemCount = 12;   // a merchant's stack: still one ask
    CHECK(ClassifyContainerChange(many) == Ask::WeaponArrival);
}

TEST_CASE("inventory arrival: ammo asks the weapon reconcile only for a type not tracked")
{
    auto ammo = Arriving(Kind::Ammo);
    CHECK(ClassifyContainerChange(ammo) == Ask::WeaponArrival);   // a new type: the reconcile adds it
    ammo.ammoTracked = true;
    CHECK(ClassifyContainerChange(ammo) == Ask::None);            // a known type: RefreshCharges' 2 Hz count
}

TEST_CASE("inventory arrival: only a weapon leaving is a departure, ungated as before")
{
    CHECK(ClassifyContainerChange(Leaving(Kind::Weapon)) == Ask::WeaponDeparture);
    auto readable = Leaving(Kind::Weapon);
    readable.extraReadable = true;
    CHECK(ClassifyContainerChange(readable) == Ask::WeaponDeparture);

    CHECK(ClassifyContainerChange(Leaving(Kind::Ammo)) == Ask::None);     // a shot: no reconcile per arrow
    CHECK(ClassifyContainerChange(Leaving(Kind::Item)) == Ask::None);     // the delta scan sees it go
    CHECK(ClassifyContainerChange(Leaving(Kind::Scroll)) == Ask::None);
}

TEST_CASE("inventory arrival: other forms, empty counts and other containers ask nothing")
{
    CHECK(ClassifyContainerChange(Arriving(Kind::Other)) == Ask::None);   // gold, flora, armour

    auto zero = Arriving(Kind::Item);
    zero.itemCount = 0;
    CHECK(ClassifyContainerChange(zero) == Ask::None);
    zero.itemCount = -1;
    CHECK(ClassifyContainerChange(zero) == Ask::None);

    auto elsewhere = Arriving(Kind::Weapon);
    elsewhere.toPlayer = false;   // a chest to a follower: not the player's
    CHECK(ClassifyContainerChange(elsewhere) == Ask::None);
}

TEST_CASE("inventory arrival: none during a load or the post-load window")
{
    constexpr Kind kKinds[] = { Kind::Weapon, Kind::Ammo, Kind::Item, Kind::Scroll };
    for (const Kind kind : kKinds) {
        auto loading = Arriving(kind);
        loading.extraReadable = false;
        CHECK(ClassifyContainerChange(loading) == Ask::None);
    }
}

TEST_CASE("inventory arrival: the spacing rule")
{
    CHECK_FALSE(ArrivalDue(false, 30000));               // nothing arrived
    CHECK(ArrivalDue(true, 30000));                      // the usual case: the next tick
    CHECK(ArrivalDue(true, kArrivalSpacingMs));          // exactly at the spacing
    CHECK_FALSE(ArrivalDue(true, kArrivalSpacingMs - 1));
    CHECK_FALSE(ArrivalDue(true, 0));                    // a pass this very tick read it
    CHECK(kArrivalSpacingMs <= 500);                     // inside the delta scans' freshness
}

TEST_CASE("weapon tick: an arrival reconciles on the next tick and takes its flag")
{
    WeaponFlags w;
    w.lastStamp = 0;
    w.Tick(100);                       // nothing pending, timer not due
    CHECK(w.reconciles == 0);
    w.arrival = true;                  // the Nordic Sword
    w.Tick(1000);
    CHECK(w.reconciles == 1);
    CHECK_FALSE(w.arrival);
}

TEST_CASE("weapon tick: a spacing-blocked arrival keeps its flag for a later tick")
{
    WeaponFlags w;
    w.lastStamp = 1000;                // a reconcile just ran
    w.arrival = true;
    w.Tick(1200);
    CHECK(w.reconciles == 0);
    CHECK(w.arrival);                  // not taken: a later tick runs it
    w.Tick(1500);
    CHECK(w.reconciles == 1);
    CHECK_FALSE(w.arrival);
}

TEST_CASE("weapon tick: any reconcile takes the arrival flag (it reads what arrived)")
{
    // A departure inside the spacing reconciles at once and takes the arrival.
    WeaponFlags w;
    w.lastStamp = 1000;
    w.arrival = true;
    w.departure = true;
    w.Tick(1100);
    CHECK(w.reconciles == 1);
    CHECK_FALSE(w.arrival);
    CHECK_FALSE(w.departure);

    // So does the 30 s timer.
    WeaponFlags t;
    t.lastStamp = 0;
    t.arrival = true;
    t.Tick(30000);
    CHECK(t.reconciles == 1);
    CHECK_FALSE(t.arrival);

    // A departure every tick cannot starve an arrival: each one takes it.
    WeaponFlags d;
    d.lastStamp = 0;
    for (std::int64_t now = 100; now <= 400; now += 100) {
        d.departure = true;
        d.arrival = true;
        d.Tick(now);
        CHECK_FALSE(d.arrival);
    }
    CHECK(d.reconciles == 4);
}

TEST_CASE("weapon tick: a primed (backdated) stamp only makes an arrival sooner")
{
    WeaponFlags w;
    w.lastStamp = 5000 - 29000;        // Main.cpp's prime: interval - retry ago
    w.arrival = true;
    w.Tick(5000);
    CHECK(w.reconciles == 1);
}

TEST_CASE("weapon tick: a drip of arrivals folds into one reconcile per spacing")
{
    // A script adding a weapon every 100 ms for a second.
    WeaponFlags w;
    for (std::int64_t now = 0; now <= 1000; now += 100) {
        w.arrival = true;
        w.Tick(now);
    }
    CHECK(w.reconciles == 3);          // now = 0, 500, 1000
    CHECK_FALSE(w.arrival);
}

TEST_CASE("delta scan: an arrival registers on the scan the timer runs anyway")
{
    ScanFlags s;
    s.lastStamp = 0;
    s.arrival = true;                  // a potion taken at 100 ms
    s.Tick(100);
    s.Tick(200);
    s.Tick(300);
    s.Tick(400);
    CHECK(s.scans == 0);               // no extra walk: the spacing is the scan's interval
    CHECK(s.arrival);
    s.Tick(500);
    CHECK(s.scans == 1);
    CHECK(s.registering == 1);
    CHECK_FALSE(s.arrival);
    s.Tick(1000);                      // the next scan follows counts only
    CHECK(s.scans == 2);
    CHECK(s.registering == 1);
}

TEST_CASE("delta scan: an arrival with a slower timer runs at the spacing")
{
    // Should the scan's interval ever exceed the spacing, an arrival still
    // runs it 500 ms after the last one.
    ScanFlags s;
    s.lastStamp = 0;
    s.arrival = true;
    s.Tick(400, 2000);
    CHECK(s.scans == 0);
    s.Tick(500, 2000);
    CHECK(s.scans == 1);
    CHECK(s.registering == 1);
    s.Tick(1500, 2000);                // nothing pending: the timer alone
    CHECK(s.scans == 1);
}

TEST_CASE("delta scan: a Take All is one registering scan")
{
    ScanFlags s;
    s.lastStamp = 0;
    for (int i = 0; i < 20; ++i) s.arrival = true;   // twenty events in one main-thread call
    s.Tick(500);
    CHECK(s.scans == 1);
    CHECK(s.registering == 1);
}
