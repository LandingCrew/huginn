// Host tests for src/core/CombatUpsert.h (0.24.29: one fixed margin, covered
// keys, the wanted clock).

#include "core/CombatUpsert.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Huginn::Core;

namespace
{
    constexpr double kInf = std::numeric_limits<double>::infinity();

    CombatUpsertGateInput OpenKey()
    {
        CombatUpsertGateInput in;
        in.enabled = true;
        in.combatLocked = true;
        in.graceMs = 600.0;
        in.sincePressMs = 5000.0;
        in.sinceShownMs = 5000.0;
        in.cooldownMs = 10000.0;
        in.sinceUpsertMs = -1.0;
        return in;
    }
}

TEST_CASE("combat upsert: the challenger must clear the margin, not reach it")
{
    const double m = 1.0;   // fCombatChallengerMargin's default
    CHECK(CombatUpsertBeats(1.001, 0.0, m));
    CHECK_FALSE(CombatUpsertBeats(1.0, 0.0, m));                // exactly on it holds
    CHECK_FALSE(CombatUpsertBeats(0.999, 0.0, m));
    // A difference, not a ratio of signs.
    CHECK(CombatUpsertBeats(0.01, -1.0, m));
    CHECK_FALSE(CombatUpsertBeats(-0.01, -1.0, m));
    // Margin 0: any better item; never a worse or an equal one.
    CHECK(CombatUpsertBeats(0.1, 0.0, 0.0));
    CHECK_FALSE(CombatUpsertBeats(0.0, 0.0, 0.0));
    CHECK_FALSE(CombatUpsertBeats(-0.1, 0.0, 0.0));
}

TEST_CASE("combat upsert: a margin below 0 (or not finite) turns it off")
{
    CHECK_FALSE(CombatUpsertBeats(100.0, -100.0, -0.5));
    CHECK_FALSE(CombatUpsertBeats(100.0, -100.0, std::nan("")));
    CHECK_FALSE(CombatUpsertBeats(100.0, -100.0, kInf));
    const std::vector<std::optional<UpsertKey>> keys{ UpsertKey{ -5.0, false }, UpsertKey{ 0.0, true } };
    const std::vector<SlotScore> challengers{ 5.0, 4.0 };
    const std::vector<std::vector<bool>> fits{ { true, true }, { true, true } };
    CHECK(PlanCombatUpserts(keys, challengers, fits, -1.0).empty());     // a covered key too
    CHECK(PlanCombatUpserts(keys, challengers, fits, std::nan("")).empty());
}

TEST_CASE("combat upsert: no measurement against an unranked or pinned score")
{
    CHECK_FALSE(CombatUpsertBeats(1.0, kUnrankedScore, 1.0));   // frozen item never scored
    CHECK_FALSE(CombatUpsertBeats(kUnrankedScore, -5.0, 1.0));
    CHECK_FALSE(CombatUpsertBeats(kPinnedScore, 0.0, 1.0));
    CHECK_FALSE(CombatUpsertBeats(1.0, kPinnedScore, 1.0));
    CHECK_FALSE(CombatUpsertBeats(std::nan(""), 0.0, 1.0));
}

TEST_CASE("combat upsert: an open key passes the gate")
{
    CHECK(DecideCombatUpsertGate(OpenKey()) == CombatUpsertGate::Open);
}

TEST_CASE("combat upsert: off, not combat-locked, wheel open")
{
    auto in = OpenKey();
    in.enabled = false;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::Off);
    in = OpenKey();
    in.combatLocked = false;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::NotCombatLocked);
    in = OpenKey();
    in.wheelOpen = true;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::WheelOpen);
}

TEST_CASE("combat upsert: never an override, a Swap Back item or a key with a hold of its own")
{
    auto in = OpenKey();
    in.shownPinned = true;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::Pinned);
    in = OpenKey();
    in.remembranceHold = true;   // a hold for this key not shown here (refused by the lock)
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::RemembranceHold);
}

TEST_CASE("combat upsert: never a wildcard")
{
    auto in = OpenKey();
    in.shownWildcard = true;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::Wildcard);
}

TEST_CASE("combat upsert: none right after the Wheeler wheel closes")
{
    CHECK(WheelClosedRecently(0.0, 600.0));
    CHECK(WheelClosedRecently(599.0, 600.0));
    CHECK_FALSE(WheelClosedRecently(600.0, 600.0));
    // fPressGraceMs = 0 (or under the floor): the press floor still holds.
    CHECK(WheelClosedRecently(100.0, 0.0));
    CHECK(WheelClosedRecently(kCombatUpsertPressFloorMs - 1.0, 0.0));
    CHECK_FALSE(WheelClosedRecently(kCombatUpsertPressFloorMs, 0.0));
    CHECK_FALSE(WheelClosedRecently(-1.0, 600.0));   // never closed
}

TEST_CASE("combat upsert: press grace -- pressed or changed less than fPressGraceMs ago")
{
    auto in = OpenKey();
    in.sincePressMs = 599.0;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::PressGrace);
    in.sincePressMs = 600.0;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::Open);
    in.sincePressMs = -1.0;   // never pressed
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::Open);

    in = OpenKey();
    in.sinceShownMs = 100.0;   // the key's item arrived 0.1 s ago
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::PressGrace);

    in.graceMs = 0.0;          // fPressGraceMs = 0: no grace gate
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::Open);
}

TEST_CASE("combat upsert: at most one per key per cooldown")
{
    auto in = OpenKey();
    in.sinceUpsertMs = 9999.0;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::Cooldown);
    in.sinceUpsertMs = 10000.0;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::Open);
    in.sinceUpsertMs = 0.0;
    in.cooldownMs = 0.0;   // fCombatUpsertCooldownSec = 0: no limit
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::Open);
}

TEST_CASE("combat upsert: a key that just took an upsert is in grace and in cooldown")
{
    // The upsert's own change stamps the key's shown time: grace blocks the
    // next run's second change before the cooldown is even asked.
    auto in = OpenKey();
    in.sinceShownMs = 100.0;
    in.sinceUpsertMs = 100.0;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::PressGrace);
    in.sinceShownMs = 700.0;
    in.sinceUpsertMs = 700.0;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::Cooldown);
}

namespace
{
    std::optional<UpsertKey> Held(SlotScore score) { return UpsertKey{ score, false }; }
    std::optional<UpsertKey> Covered(SlotScore score) { return UpsertKey{ score, true }; }
}

TEST_CASE("combat upsert: planning pairs the widest leads, one challenger per key")
{
    const double m = 1.2;
    // Keys 0 and 2 open, key 1 not.
    const std::vector<std::optional<UpsertKey>> keys{ Held(-1.0), std::nullopt, Held(0.0) };
    const std::vector<SlotScore> challengers{ 1.5, 0.5, 2.0 };
    const std::vector<std::vector<bool>> fits{
        { true, true, true },
        { true, true, true },
        { true, true, true },
    };
    const auto picks = PlanCombatUpserts(keys, challengers, fits, m);
    REQUIRE(picks.size() == 2);
    // Widest first: challenger 2 (2.0) on key 0 (-1.0), +3.0.
    CHECK(picks[0].key == 0);
    CHECK(picks[0].challenger == 2);
    CHECK(picks[0].lead == doctest::Approx(3.0));
    CHECK_FALSE(picks[0].covered);
    // Then challenger 0 (1.5) on key 2 (0.0): +1.5 > 1.2. Challenger 1 never clears.
    CHECK(picks[1].key == 2);
    CHECK(picks[1].challenger == 0);
}

TEST_CASE("combat upsert: a challenger goes only where it fits, and none past the margin means none")
{
    const std::vector<std::optional<UpsertKey>> keys{ Held(-1.0), Held(-1.0) };
    const std::vector<SlotScore> challengers{ 2.0 };
    const std::vector<std::vector<bool>> fits{ { false }, { true } };
    const auto picks = PlanCombatUpserts(keys, challengers, fits, 1.0);
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].key == 1);

    const std::vector<SlotScore> weak{ -0.1 };   // +0.9 < 1.0
    CHECK(PlanCombatUpserts(keys, weak, fits, 1.0).empty());
}

TEST_CASE("combat upsert: each key asks its best fitting challenger only")
{
    // Key 0 on 0.0. The best fitting challenger (1.5) misses a margin of 2; a
    // lower one cannot clear it, so nothing is asked further down.
    const std::vector<std::optional<UpsertKey>> keys{ Held(0.0) };
    const std::vector<SlotScore> challengers{ 3.0, 1.5, 1.0 };
    const std::vector<std::vector<bool>> fits{ { false, true, true } };
    CHECK(PlanCombatUpserts(keys, challengers, fits, 2.0).empty());
    // A challenger placed on another key this run is not "the best" for the next.
    const std::vector<std::optional<UpsertKey>> two{ Held(0.0), Held(-0.1) };
    const std::vector<std::vector<bool>> fitsTwo{ { true, true, false }, { true, true, false } };
    const auto both = PlanCombatUpserts(two, challengers, fitsTwo, 1.0);
    REQUIRE(both.size() == 2);
    CHECK(both[0].key == 1);          // +3.1, the widest lead
    CHECK(both[0].challenger == 0);
    CHECK(both[1].key == 0);
    CHECK(both[1].challenger == 1);   // +1.5: the best one left for key 0
}

TEST_CASE("combat upsert: ties go to the lower key, then the lower challenger")
{
    const std::vector<std::optional<UpsertKey>> keys{ Held(0.0), Held(0.0) };
    const std::vector<SlotScore> challengers{ 2.0, 2.0 };
    const std::vector<std::vector<bool>> fits{ { true, true }, { true, true } };
    const auto picks = PlanCombatUpserts(keys, challengers, fits, 1.0);
    REQUIRE(picks.size() == 2);
    CHECK(picks[0].key == 0);
    CHECK(picks[0].challenger == 0);
    CHECK(picks[1].key == 1);
    CHECK(picks[1].challenger == 1);
}

TEST_CASE("combat upsert: short fits rows and missing keys read as no")
{
    const std::vector<std::optional<UpsertKey>> keys{ Held(-5.0), Held(-5.0), Held(-5.0) };
    const std::vector<SlotScore> challengers{ 2.0, 3.0 };
    const std::vector<std::vector<bool>> fits{ { true } };   // key 0: challenger 0 only; keys 1, 2: none
    const auto picks = PlanCombatUpserts(keys, challengers, fits, 1.0);
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].key == 0);
    CHECK(picks[0].challenger == 0);
}

TEST_CASE("combat upsert: a covered key takes any challenger, ahead of the keys that need a lead")
{
    // Key 0 holds the Resist Fire just drunk: its buff runs, the filter
    // dropped it, and its score is the one it was locked on (+4.0). Key 1 is
    // ordinary at -3.0.
    const std::vector<std::optional<UpsertKey>> keys{ Covered(4.0), Held(-3.0) };
    const std::vector<SlotScore> challengers{ 2.0, 0.5 };
    const std::vector<std::vector<bool>> fits{ { true, true }, { true, true } };
    const auto one = PlanCombatUpserts(keys, challengers, fits, 1.0, 1);
    REQUIRE(one.size() == 1);
    CHECK(one[0].key == 0);           // covered first, though key 1's lead (+5.0) is wider
    CHECK(one[0].challenger == 0);
    CHECK(one[0].covered);
    // Measured on the stale score, the same key would hold: 2.0 is behind 4.0.
    const std::vector<std::optional<UpsertKey>> stale{ Held(4.0) };
    CHECK(PlanCombatUpserts(stale, challengers, { { true, true } }, 1.0).empty());
    // A covered key still takes only a challenger that fits it, and only a ranked one.
    const std::vector<std::optional<UpsertKey>> coveredOnly{ Covered(4.0) };
    CHECK(PlanCombatUpserts(coveredOnly, challengers, { { false, false } }, 1.0).empty());
    const std::vector<SlotScore> unranked{ kUnrankedScore };
    CHECK(PlanCombatUpserts(coveredOnly, unranked, { { true } }, 1.0).empty());
    // Both, no limit: the covered key, then key 1 with the challenger left (+3.5).
    const auto both = PlanCombatUpserts(keys, challengers, fits, 1.0);
    REQUIRE(both.size() == 2);
    CHECK(both[1].key == 1);
    CHECK(both[1].challenger == 1);
    CHECK(both[1].lead == doctest::Approx(3.5));
}

TEST_CASE("combat upsert: a key the allocator wants for an override or hold is left to it")
{
    // A non-urgent override waiting out fMinLockDurationMs: an upsert first
    // would be C -> B -> override on one key, and would restart the wait.
    auto in = OpenKey();
    in.wantedPinned = true;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::WantedPinned);
}

TEST_CASE("combat upsert: a press holds its key for the floor even with fPressGraceMs = 0")
{
    auto in = OpenKey();
    in.graceMs = 0.0;
    in.sincePressMs = 250.0;   // a tap waiting out the 300 ms double-tap window
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::PressGrace);
    in.sincePressMs = kCombatUpsertPressFloorMs;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::Open);
    // A longer double-tap window asks for longer (NoteKeyPress at key up).
    in.pressFloorMs = 700.0;
    in.sincePressMs = 650.0;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::PressGrace);
    // fPressGraceMs above the floor wins.
    in = OpenKey();
    in.graceMs = 1500.0;
    in.sincePressMs = 1000.0;
    CHECK(DecideCombatUpsertGate(in) == CombatUpsertGate::PressGrace);
}

TEST_CASE("combat upsert: at most maxPicks per run")
{
    const std::vector<std::optional<UpsertKey>> keys{ Held(-5.0), Held(-5.0) };
    const std::vector<SlotScore> challengers{ 2.0, 3.0 };
    const std::vector<std::vector<bool>> fits{ { true, true }, { true, true } };
    const auto picks = PlanCombatUpserts(keys, challengers, fits, 1.0, 1);
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].key == 0);         // widest: 3.0 on key 0 (+8.0)
    CHECK(picks[0].challenger == 1);
}

TEST_CASE("combat upsert memory: the page takes one upsert per spacing")
{
    CombatUpsertMemory mem;
    CHECK(mem.PageOpen(1000.0, kCombatUpsertPageSpacingMs));
    mem.NoteUpsert(1000.0);
    CHECK_FALSE(mem.PageOpen(1100.0, kCombatUpsertPageSpacingMs));
    CHECK_FALSE(mem.PageOpen(1000.0 + kCombatUpsertPageSpacingMs - 1.0, kCombatUpsertPageSpacingMs));
    CHECK(mem.PageOpen(1000.0 + kCombatUpsertPageSpacingMs, kCombatUpsertPageSpacingMs));
    mem.EndFight();
    CHECK(mem.PageOpen(1100.0, kCombatUpsertPageSpacingMs));
}

TEST_CASE("combat upsert memory: any departure stays out for a while, an upsert's too (review, PR #254)")
{
    // 0.24.29: no departure is barred for the fight. The item an upsert
    // displaced (A) is out for recentMs like any other (C), then may come back.
    CombatUpsertMemory mem;
    mem.NoteLeft({ 0xA, 0, "Potion A" }, 1000.0);   // an upsert displaced it
    mem.NoteLeft({ 0xC, 0, "Spell C" }, 1000.0);    // an override broke its key
    CHECK(mem.Excluded(0xA, 0, "Potion A", 5000.0, 10000.0));      // left 4 s ago
    CHECK(mem.Excluded(0xC, 0, "Spell C", 5000.0, 10000.0));
    CHECK_FALSE(mem.Excluded(0xA, 0, "Potion A", 11000.0, 10000.0));
    CHECK_FALSE(mem.Excluded(0xC, 0, "Spell C", 11000.0, 10000.0));
    CHECK(mem.Excluded(0xF, 0, "Potion A", 2000.0, 10000.0));      // same name, other form
    CHECK_FALSE(mem.Excluded(0xB, 0, "Other", 2000.0, 10000.0));
    // Leaving again restarts the wait.
    mem.NoteLeft({ 0xA, 0, "Potion A" }, 9000.0);
    CHECK(mem.Excluded(0xA, 0, "Potion A", 11000.0, 10000.0));
    mem.Prune(11000.0, 10000.0);
    CHECK(mem.Size() == 1);                                        // C pruned, A (left at 9 s) kept
    mem.EndFight();
    CHECK(mem.Size() == 1);                                        // ages out on its own
    mem.Prune(19000.0, 10000.0);
    CHECK(mem.Size() == 0);
}

TEST_CASE("combat wanted clock: an item keeps its start while it stays wanted")
{
    CombatWantedClock clock;
    clock.Note({ { 0xA, 0, "Potion A" }, { 0xB, 0, "Spell B" } }, 1000.0);
    CHECK(clock.ForMs(0xA, 0, "Potion A", 1000.0) == 0.0);
    clock.Note({ { 0xA, 0, "Potion A" }, { 0xB, 0, "Spell B" } }, 1100.0);
    clock.Note({ { 0xA, 0, "Potion A" } }, 1200.0);   // B stops being wanted
    CHECK(clock.ForMs(0xA, 0, "Potion A", 2500.0) == doctest::Approx(1500.0));
    CHECK(clock.ForMs(0xB, 0, "Spell B", 2500.0) < 0.0);
    // B back: a flicker starts it over.
    clock.Note({ { 0xA, 0, "Potion A" }, { 0xB, 0, "Spell B" } }, 1300.0);
    CHECK(clock.ForMs(0xB, 0, "Spell B", 1400.0) == doctest::Approx(100.0));
    // The same name on another form is the same item (as post-lock dedup).
    CHECK(clock.ForMs(0xF, 0, "Potion A", 1300.0) == doctest::Approx(300.0));
    // A stack is its own item unless the name matches; an empty name never does.
    clock.Note({ { 0xC, 7, "" } }, 2000.0);
    CHECK(clock.ForMs(0xC, 7, "", 2100.0) == doctest::Approx(100.0));
    CHECK(clock.ForMs(0xC, 8, "", 2100.0) < 0.0);
    clock.Clear();
    CHECK(clock.Size() == 0);
}

TEST_CASE("combat wanted clock: time wanted while shown on a key does not count once it leaves (review, PR #254)")
{
    // A sits on key 0 and on the memoryless page for 10 s. The locker notes
    // only the wanted items no key shows, so A is not on the clock while
    // shown. B upserts onto key 0 at 10 s; from 10.1 s A is wanted and shown
    // nowhere, so its clock starts then, not at 0.
    CombatWantedClock clock;
    for (double t = 0.0; t < 10000.0; t += 100.0) {
        clock.Note({ { 0xB, 0, "Spell B" } }, t);   // A shown: not noted
    }
    CHECK(clock.ForMs(0xA, 0, "Potion A", 10000.0) < 0.0);
    clock.Note({ { 0xA, 0, "Potion A" } }, 10100.0);
    CHECK(clock.ForMs(0xA, 0, "Potion A", 10100.0 + 1499.0) < 1500.0);   // under fCombatWantedSec
    CHECK(clock.ForMs(0xA, 0, "Potion A", 10100.0 + 1500.0) == doctest::Approx(1500.0));
}

TEST_CASE("combat wanted clock: a suspension does not count (alt-tab, the console; 0.24.29)")
{
    // In the log of 2026-11-10 a 122 s console pause let three Resist Frost
    // potions take keys at "wanted 122.0s", seen for no game time at all.
    CombatWantedClock clock;
    clock.Note({ { 0xA, 0, "Potion A" } }, 1000.0);
    clock.Skip(122000.0);
    clock.Note({ { 0xA, 0, "Potion A" } }, 123100.0);
    CHECK(clock.ForMs(0xA, 0, "Potion A", 123100.0) == doctest::Approx(100.0));
    clock.Skip(0.0);
    clock.Skip(-5.0);   // never moves a wait back
    CHECK(clock.ForMs(0xA, 0, "Potion A", 124600.0) == doctest::Approx(1600.0));
}

TEST_CASE("combat upsert wake: a run when a waiting challenger's time gates open (review, PR #254)")
{
    // The wanted clock moves only on a run, and a quiet fight skips runs: the
    // locker names the time the next wait matures, and the skip gates force
    // one run then (PipelineCoordinator::NeedsForcedRun).
    constexpr double kNever = -std::numeric_limits<double>::infinity();
    const double inf = std::numeric_limits<double>::infinity();

    // Resist Fire wanted since 10.0 s, fCombatWantedSec 1.5 s: the run at
    // 10.1 s schedules one at 11.5 s, and nothing once it has matured.
    const double matures = 10000.0 + 1500.0;
    CHECK(NextUpsertWakeMs({ UpsertOpenAtMs(matures, kNever, kNever, kNever, kNever) }, 10100.0) ==
          doctest::Approx(11500.0));
    CHECK(NextUpsertWakeMs({ UpsertOpenAtMs(matures, kNever, kNever, kNever, kNever) }, 11500.0) == inf);
    CHECK(NextUpsertWakeMs({}, 10100.0) == inf);

    // The latest gate decides: off a key until 13 s, the page open at 12 s.
    CHECK(UpsertOpenAtMs(matures, 13000.0, 12000.0, kNever, kNever) == doctest::Approx(13000.0));
    CHECK(UpsertOpenAtMs(matures, kNever, 12000.0, 12100.0, kNever) == doctest::Approx(12100.0));
    CHECK(UpsertOpenAtMs(matures, kNever, kNever, kNever, 11800.0) == doctest::Approx(11800.0));
    // The earliest challenger wakes the pipeline.
    CHECK(NextUpsertWakeMs({ 14000.0, 11600.0, 9000.0 }, 10100.0) == doctest::Approx(11600.0));

    // The memory's opening times.
    CombatUpsertMemory mem;
    CHECK(mem.PageOpenAtMs(kCombatUpsertPageSpacingMs) == kNever);
    CHECK(mem.ExcludedUntilMs(0xA, 0, "Potion A", 3000.0) == kNever);
    mem.NoteUpsert(5000.0);
    mem.NoteLeft({ 0xA, 0, "Potion A" }, 5000.0);
    CHECK(mem.PageOpenAtMs(kCombatUpsertPageSpacingMs) == doctest::Approx(5000.0 + kCombatUpsertPageSpacingMs));
    CHECK(mem.ExcludedUntilMs(0xA, 0, "Potion A", 3000.0) == doctest::Approx(8000.0));
    CHECK(mem.ExcludedUntilMs(0xF, 0, "Potion A", 3000.0) == doctest::Approx(8000.0));   // same name
    // Consistent with Excluded and PageOpen at the edge.
    CHECK(mem.Excluded(0xA, 0, "Potion A", 7999.0, 3000.0));
    CHECK_FALSE(mem.Excluded(0xA, 0, "Potion A", 8000.0, 3000.0));
    CHECK(mem.PageOpen(5000.0 + kCombatUpsertPageSpacingMs, kCombatUpsertPageSpacingMs));
}

TEST_CASE("combat upsert wake: how long a key closed on time stays closed")
{
    CHECK(CombatUpsertGateWaitMs(OpenKey()) == 0.0);
    auto in = OpenKey();
    in.sincePressMs = 100.0;   // pressed: max(grace 600, floor 500) from the press
    CHECK(CombatUpsertGateWaitMs(in) == doctest::Approx(500.0));
    in = OpenKey();
    in.sinceShownMs = 200.0;   // changed: the grace from the change
    CHECK(CombatUpsertGateWaitMs(in) == doctest::Approx(400.0));
    in = OpenKey();
    in.sinceUpsertMs = 4000.0;   // cooldown 10 s
    in.sinceShownMs = 4000.0;
    CHECK(CombatUpsertGateWaitMs(in) == doctest::Approx(6000.0));
    in.sincePressMs = 100.0;   // both: the later one
    CHECK(CombatUpsertGateWaitMs(in) == doctest::Approx(6000.0));
    // A gate that opens on an event, not a time.
    in = OpenKey();
    in.shownPinned = true;
    CHECK(CombatUpsertGateWaitMs(in) == std::numeric_limits<double>::infinity());
    in = OpenKey();
    in.wheelOpen = true;
    CHECK(CombatUpsertGateWaitMs(in) == std::numeric_limits<double>::infinity());
}

namespace
{
    // One run of SlotLocker::ApplyCombatUpserts's sequence on frozen keys,
    // through the real core pieces: page spacing, the departure memory, the
    // planner with one pick per run.
    struct Page
    {
        struct Key
        {
            uint32_t formID = 0;
            std::string name;
            SlotScore score = 0.0;
            bool fitsAll = true;   ///< fits every key's class (else only the key the allocator placed it on)
        };
        std::vector<Key> keys;
        CombatUpsertMemory mem;
        int changes = 0;

        void Run(double nowMs, const std::vector<Key>& wanted, double margin, double recentMs, double skipLead = 0.0)
        {
            mem.Prune(nowMs, recentMs);
            const bool pageOpen = mem.PageOpen(nowMs, kCombatUpsertPageSpacingMs);
            const double spacedLead = SkipSpacingLead(skipLead, margin);
            const bool skipOpen = spacedLead > 0.0 && mem.PageOpen(nowMs, kCombatUpsertSkipFloorMs);
            if (!pageOpen && !skipOpen) return;
            std::vector<std::optional<UpsertKey>> frozen;
            for (const auto& k : keys) frozen.push_back(UpsertKey{ k.score, false });
            std::vector<SlotScore> scores;
            std::vector<std::size_t> src;
            for (std::size_t j = 0; j < wanted.size(); ++j) {
                const auto& c = wanted[j];
                bool shown = false;
                for (const auto& k : keys) shown = shown || k.formID == c.formID;
                if (shown || mem.Excluded(c.formID, 0, c.name, nowMs, recentMs)) continue;
                src.push_back(j);
                scores.push_back(c.score);
            }
            std::vector<std::vector<bool>> fits(keys.size(), std::vector<bool>(src.size(), false));
            for (std::size_t k = 0; k < keys.size(); ++k) {
                for (std::size_t c = 0; c < src.size(); ++c) {
                    fits[k][c] = src[c] == k || wanted[src[c]].fitsAll;
                }
            }
            for (const auto& p : PlanCombatUpserts(frozen, scores, fits, margin, 1, pageOpen ? 0.0 : spacedLead)) {
                auto& key = keys[p.key];
                mem.NoteLeft({ key.formID, 0, key.name }, nowMs);
                mem.NoteUpsert(nowMs);
                key = wanted[src[p.challenger]];
                ++changes;
            }
        }
    };
}

TEST_CASE("combat upsert: no cascade through the item an upsert displaced (verifier, PR #208)")
{
    // Key k (Regular) frozen on healing potion A (s=0); key j (Healing) frozen
    // on C (s=-1.5). The seating wants B (damage, s=+1.5, fits only k) on k and
    // A on j. Run 1: B takes k. After that A, shown nowhere and the allocator's
    // pick for j, must NOT take j at once: A moving k -> j in 0.1 s is the
    // home-key move the combat lock defers, as two changes. 0.24.29 (review of
    // PR #254): once A has been off its key for recentMs it may come back,
    // here on j, where it still leads C by more than the margin.
    const double b = 1.0;
    const double recentMs = 10000.0;
    Page page;
    page.keys = { { 0xA, "Potion A", 0.0, true }, { 0xC, "Spell C", -1.5, true } };
    const std::vector<Page::Key> wanted{ { 0xB, "Spell B", 1.5, false }, { 0xA, "Potion A", 0.0, true } };
    page.Run(1000.0, wanted, b, recentMs);
    REQUIRE(page.changes == 1);
    CHECK(page.keys[0].formID == 0xB);
    for (double t = 1100.0; t < 1000.0 + recentMs; t += 100.0) {   // past the page spacing, inside recentMs
        page.Run(t, wanted, b, recentMs);
    }
    CHECK(page.changes == 1);
    CHECK(page.keys[1].formID == 0xC);
    page.Run(1000.0 + recentMs, wanted, b, recentMs);
    CHECK(page.changes == 2);
    CHECK(page.keys[1].formID == 0xA);
    CHECK(page.keys[0].formID == 0xB);
}

TEST_CASE("combat upsert: the challenger the ranking wants most goes first, not the widest lead (0.24.41)")
{
    // 2026-11-28 21:01:23: key 0 shows a Steel Sword (0.68), which only the
    // jump potion fits; key 1 a scroll (1.13), which both fit. By lead alone the
    // potion (2.65, +1.97) went ahead of Featherfall (2.69, +1.56), the #1.
    const std::vector<std::optional<UpsertKey>> keys{ Held(0.684), Held(1.125) };
    const std::vector<SlotScore> challengers{ 2.651, 2.688 };   // 0 = Fortify Jump, 1 = Featherfall
    const std::vector<std::vector<bool>> fits{ { true, false }, { true, true } };
    const auto picks = PlanCombatUpserts(keys, challengers, fits, 1.0, 1);
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].challenger == 1);
    CHECK(picks[0].key == 1);
    // Unlimited picks: the potion still gets key 0 after it.
    const auto all = PlanCombatUpserts(keys, challengers, fits, 1.0);
    REQUIRE(all.size() == 2);
    CHECK(all[1].challenger == 0);
    CHECK(all[1].key == 0);
}

TEST_CASE("combat upsert: one challenger best for two keys takes the one it leads most")
{
    const std::vector<std::optional<UpsertKey>> keys{ Held(0.5), Held(-1.0) };
    const std::vector<SlotScore> challengers{ 3.0 };
    const std::vector<std::vector<bool>> fits{ { true }, { true } };
    const auto picks = PlanCombatUpserts(keys, challengers, fits, 1.0, 1);
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].key == 1);   // +4.0 over +2.5
}

TEST_CASE("combat upsert: the skip-spacing lead -- off at 0, or at or under the margin (0.24.41)")
{
    CHECK(SkipSpacingLead(3.0, 1.0) == doctest::Approx(3.0));
    CHECK(SkipSpacingLead(0.5, 1.0) == 0.0);                    // under the margin: every upsert would skip
    CHECK(SkipSpacingLead(3.0, 3.0) == 0.0);                    // at it, too
    CHECK(SkipSpacingLead(3.0, 4.0) == 0.0);
    CHECK(SkipSpacingLead(0.0, 1.0) == 0.0);
    CHECK(SkipSpacingLead(-1.0, 1.0) == 0.0);
    CHECK(SkipSpacingLead(std::nan(""), 1.0) == 0.0);
    CHECK(SkipSpacingLead(3.0, -1.0) == 0.0);                   // the upsert off
}

TEST_CASE("combat upsert: inside the spacing only a lead past the required one, never a covered key")
{
    const std::vector<std::optional<UpsertKey>> keys{ Held(0.0), Held(2.0) };
    const std::vector<SlotScore> challengers{ 2.5, 6.6 };
    const std::vector<std::vector<bool>> fits{ { true, false }, { false, true } };
    // +2.5 on key 0 misses 3.0; +4.6 on key 1 clears it.
    auto picks = PlanCombatUpserts(keys, challengers, fits, 1.0, 1, 3.0);
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].key == 1);
    CHECK(picks[0].lead == doctest::Approx(4.6));
    // Nothing clears it: nothing.
    const std::vector<SlotScore> modest{ 2.5, 4.0 };
    CHECK(PlanCombatUpserts(keys, modest, fits, 1.0, 1, 3.0).empty());
    // A covered key asks no lead, so it waits for the page.
    const std::vector<std::optional<UpsertKey>> covered{ Covered(5.0) };
    const std::vector<SlotScore> any{ 1.0 };
    const std::vector<std::vector<bool>> one{ { true } };
    CHECK(PlanCombatUpserts(covered, any, one, 1.0, 1, 3.0).empty());
    CHECK(PlanCombatUpserts(covered, any, one, 1.0, 1).size() == 1);
}

TEST_CASE("combat upsert: a big lead lands inside the page's spacing; a modest one waits (0.24.41)")
{
    // 2026-11-19 14:38: a resist potion took key 0; 0.4 s later Healing Hands,
    // +6.57 over its key, waited 2.6 s for the spacing.
    const double b = 1.0;
    Page page;
    page.keys = { { 0x1, "Steel Sword", 0.117, false }, { 0x2, "Telepathic Instinct", 0.034, false } };
    page.Run(1000.0, { { 0x3, "Resist Fire", 3.595, false } }, b, 10000.0, 3.0);
    CHECK(page.changes == 1);
    // key 1's challenger, inside the spacing
    std::vector<Page::Key> next{ { 0x9, "pad", -9.0, false }, { 0x4, "Healing Hands", 6.606, false } };
    page.Run(1400.0, next, b, 10000.0, 3.0);
    CHECK(page.changes == 1);   // inside the skip's floor
    page.Run(1000.0 + kCombatUpsertSkipFloorMs, next, b, 10000.0, 3.0);
    CHECK(page.changes == 2);
    CHECK(page.keys[1].formID == 0x4);
    // The same with the skip off: it waits for the page.
    Page off;
    off.keys = { { 0x1, "Steel Sword", 0.117, false }, { 0x2, "Telepathic Instinct", 0.034, false } };
    off.Run(1000.0, { { 0x3, "Resist Fire", 3.595, false } }, b, 10000.0, 0.0);
    off.Run(1400.0, next, b, 10000.0, 0.0);
    CHECK(off.changes == 1);
    off.Run(1000.0 + kCombatUpsertPageSpacingMs, next, b, 10000.0, 0.0);
    CHECK(off.changes == 2);
    // A modest lead (+1.5) inside the spacing waits even with the skip on.
    Page modest;
    modest.keys = { { 0x1, "Steel Sword", 0.117, false }, { 0x2, "Scroll", 1.1, false } };
    modest.Run(1000.0, { { 0x3, "Resist Fire", 3.595, false } }, b, 10000.0, 3.0);
    modest.Run(2400.0, { { 0x9, "pad", -9.0, false }, { 0x5, "Featherfall", 2.6, false } }, b, 10000.0, 3.0);
    CHECK(modest.changes == 1);
}

TEST_CASE("combat upsert: a big lead whose answer another key shows waits out the spacing (0.24.41)")
{
    // 2026-11-29 13:32:51-52: Fire Shell on Self (resist_fire) skipped onto
    // key 7, then a Resist Fire potion (resist_fire) skipped onto key 6.
    const int resistFire = 42;
    const int melee = 7;
    const std::vector<std::optional<UpsertKey>> keys{ Held(0.7), std::nullopt, Held(0.3) };
    const std::vector<SlotScore> challengers{ 3.74 };
    const std::vector<std::vector<bool>> fits{ { true }, { false }, { true } };
    // Key 1 (not open) shows Fire Shell on Self: the potion waits.
    const std::vector<int> page{ melee, resistFire, kNoAnswer };
    CHECK(PlanCombatUpserts(keys, challengers, fits, 1.0, 1, 3.0, page, { resistFire }).empty());
    // 0.24.42: with the page open, too.
    CHECK(PlanCombatUpserts(keys, challengers, fits, 1.0, 1, 0.0, page, { resistFire }).empty());
    CHECK(PlanCombatUpserts(keys, challengers, fits, 1.0, 1, 0.0, page, { kNoAnswer }).size() == 1);
    // Another answer skips.
    auto picks = PlanCombatUpserts(keys, challengers, fits, 1.0, 1, 3.0, page, { melee + 1 });
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].key == 2);   // the wider lead
    // The answer on the key it replaces does not count: a stronger resist
    // over a weaker one skips.
    const std::vector<int> onItsKey{ melee, kNoAnswer, resistFire };
    picks = PlanCombatUpserts(keys, challengers, fits, 1.0, 1, 3.0, onItsKey, { resistFire });
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].key == 2);
    // ... but not onto key 0 while key 2 still shows it.
    const std::vector<std::vector<bool>> onlyKey0{ { true }, { false }, { false } };
    CHECK(PlanCombatUpserts(keys, challengers, onlyKey0, 1.0, 1, 3.0, onItsKey, { resistFire }).empty());
    // The next challenger down, with another answer, skips in its place
    // (review of #263): Healing Hands is not kept waiting by the potion.
    const int heal = 9;
    const std::vector<SlotScore> two{ 6.0, 5.0 };
    const std::vector<std::vector<bool>> both{ { true, true }, { false, false }, { false, false } };
    picks = PlanCombatUpserts(keys, two, both, 1.0, 1, 3.0, page, { resistFire, heal });
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].key == 0);
    CHECK(picks[0].challenger == 1);
    // ... but not one whose lead falls short.
    const std::vector<SlotScore> weak{ 6.0, 3.0 };
    CHECK(PlanCombatUpserts(keys, weak, both, 1.0, 1, 3.0, page, { resistFire, heal }).empty());
    // No answer never matches.
    CHECK_FALSE(AnsweredOnAnotherKey({ kNoAnswer, kNoAnswer }, 0, kNoAnswer));
    CHECK(AnsweredOnAnotherKey({ 3, 5 }, 0, 5));
    CHECK_FALSE(AnsweredOnAnotherKey({ 3, 5 }, 1, 5));
}

TEST_CASE("combat upsert: an item's answer is its first specific effect (0.24.42)")
{
    using Effect::Col;
    const auto col = [](Col c) { return static_cast<int>(c); };
    // Fire Shell on Self: target_element_fire x resist_fire leads.
    CHECK(AnswerOf(std::vector<AnswerTerm>{ { col(Col::resist_fire), 3.09 }, { col(Col::kind_spell), 0.25 } }) ==
          col(Col::resist_fire));
    // A descriptor first: the first specific after it.
    CHECK(AnswerOf(std::vector<AnswerTerm>{ { col(Col::kind_spell), 1.0 }, { col(Col::restore_magicka), 0.8 } }) ==
          col(Col::restore_magicka));
    // A weapon: no answer (weapon_melee, a family).
    CHECK(AnswerOf(std::vector<AnswerTerm>{ { col(Col::weapon_melee), 1.0 }, { col(Col::damage), 0.5 } }) == kNoAnswer);
    // A term that takes from the score, an empty one, a cross-feature past the columns: none.
    CHECK(AnswerOf(std::vector<AnswerTerm>{ { col(Col::resist_fire), -0.5 }, { -1, 0.0 },
              { static_cast<int>(Effect::kColumnCount) + 3, 2.0 } }) == kNoAnswer);
    CHECK(AnswerOf(std::vector<AnswerTerm>{}) == kNoAnswer);
}

TEST_CASE("combat upsert: the one-answer refill checks changed keys and repeats (0.24.42)")
{
    // Key 1: an override (not eligible); 7 repeats it unchanged; 4 and 5
    // with one answer, unchanged; 6 changed to an answer no other key shows;
    // 3 no answer; 0 and 2 unique and unchanged.
    const std::vector<int> answers{ 5, 2, 9, kNoAnswer, 4, 4, 1, 2 };
    std::vector<bool> eligible(8, true);
    eligible[1] = false;
    std::vector<bool> changed(8, false);
    changed[6] = true;
    std::vector<bool> isOverride(8, false);
    isOverride[1] = true;
    const std::vector<double> scores{ 1.0, 9.0, 2.0, 3.0, 4.0, 6.0, 5.0, 8.0 };

    // The fight's first run: every repeat, the shown by score, then the changed.
    const auto start = OneAnswerChecks(answers, eligible, changed, scores, isOverride, true);
    const std::vector<std::size_t> atStart{ 7, 5, 4, 6 };
    CHECK(start == atStart);

    // Later: 4 and 5 are not looked at again (an answer read from the top
    // terms moves: two frost spells read as one for a moment, 2026-11-30
    // 20:44:42); the repeat of the override still is.
    const auto later = OneAnswerChecks(answers, eligible, changed, scores, isOverride, false);
    const std::vector<std::size_t> afterStart{ 7, 6 };
    CHECK(later == afterStart);

    // A newcomer gives way to the key already showing its answer, whatever
    // the scores: at the start that key settles first; later it is not
    // checked at all and keeps its answer, so only the newcomer is.
    const auto newcomer = OneAnswerChecks({ 3, 3 }, { true, true }, { true, false }, { 9.0, 1.0 }, { false, false }, true);
    const std::vector<std::size_t> shownFirst{ 1, 0 };
    CHECK(newcomer == shownFirst);
    const auto newcomerLater = OneAnswerChecks({ 3, 3 }, { true, true }, { true, false }, { 9.0, 1.0 }, { false, false }, false);
    const std::vector<std::size_t> onlyNewcomer{ 0 };
    CHECK(newcomerLater == onlyNewcomer);

    // Nothing changed, nothing repeats: nothing is checked.
    CHECK(OneAnswerChecks({ 1, 2, 3 }, std::vector<bool>(3, true), std::vector<bool>(3, false), { 1.0, 2.0, 3.0 },
        std::vector<bool>(3, false), true).empty());
    // A changed key with no answer, or a repeat that may not be refilled: not checked.
    CHECK(OneAnswerChecks({ kNoAnswer, 2 }, { true, true }, { true, false }, { 1.0, 2.0 }, { false, false }, true).empty());
    const auto pinned = OneAnswerChecks({ 2, 2 }, { false, true }, { false, false }, { 1.0, 2.0 }, { false, false }, true);
    const std::vector<std::size_t> onlyKey1{ 1 };
    CHECK(pinned == onlyKey1);
}

TEST_CASE("combat upsert: an effect cast at someone else is another answer (0.24.42)")
{
    using Effect::Col;
    const int fire = static_cast<int>(Col::resist_fire);
    const int fireOthers = AnswerAtOthers(fire);
    CHECK(fireOthers != fire);
    CHECK(AnswerAtOthers(kNoAnswer) == kNoAnswer);
    CHECK(AnswerAtOthers(fireOthers) == fireOthers);   // once only
    CHECK(AnswerName(fire) == "resist_fire");
    CHECK(AnswerName(fireOthers) == "resist_fire at others");
    CHECK(AnswerName(kNoAnswer) == "none");
    // A Resist Fire potion for the player on key 1: Fire Shell on Target (for
    // the follower) may still take key 0; a second potion may not.
    const std::vector<std::optional<UpsertKey>> keys{ Held(1.0), std::nullopt };
    const std::vector<std::vector<bool>> fits{ { true, true }, { false, false } };
    auto picks = PlanCombatUpserts(keys, { 3.0, 2.8 }, fits, 1.0, 1, 0.0, { kNoAnswer, fire }, { fire, fireOthers });
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].challenger == 1);
}

TEST_CASE("combat upsert: an override's item it did not rank answers from cap(i) (0.24.42)")
{
    // 2026-11-29 16:16: the follower-heal override's Healing Hands and
    // Critical Magicka's potion had no terms, so their keys blocked nothing.
    using Effect::Col;
    struct CapValue { Col col; float v; };
    const auto col = [](Col c) { return static_cast<int>(c); };
    CHECK(AnswerOfCap(std::vector<CapValue>{ { Col::restore_magicka, 1.0f } }) == col(Col::restore_magicka));
    // The largest specific column, descriptors and families skipped.
    CHECK(AnswerOfCap(std::vector<CapValue>{ { Col::kind_spell, 5.0f }, { Col::resist_fire, 0.4f },
              { Col::restore_health_other, 0.9f } }) == col(Col::restore_health_other));
    // A tie: the first.
    CHECK(AnswerOfCap(std::vector<CapValue>{ { Col::resist_fire, 0.5f }, { Col::resist_frost, 0.5f } }) ==
          col(Col::resist_fire));
    // Only descriptors, a weapon, nothing positive, nothing: none.
    CHECK(AnswerOfCap(std::vector<CapValue>{ { Col::weapon_melee, 1.0f }, { Col::kind_spell, 1.0f } }) == kNoAnswer);
    CHECK(AnswerOfCap(std::vector<CapValue>{ { Col::restore_magicka, -1.0f } }) == kNoAnswer);
    CHECK(AnswerOfCap(std::vector<CapValue>{}) == kNoAnswer);
}

TEST_CASE("combat upsert: no challenger repeats another key's answer, the page open or not (0.24.42)")
{
    // 2026-11-29 14:17:34: Restore Magicka (Faint) took key 2 while keys 1
    // and 7 showed magicka potions.
    const int magicka = 54;
    const int frost = 61;
    const std::vector<std::optional<UpsertKey>> keys{ Held(1.9), std::nullopt };
    const std::vector<int> page{ kNoAnswer, magicka };
    const std::vector<std::vector<bool>> fits{ { true, true }, { false, false } };
    // The potion is blocked; Ice Spike (2.95, +1.05) takes the key.
    auto picks = PlanCombatUpserts(keys, { 3.04, 2.95 }, fits, 1.0, 1, 0.0, page, { magicka, frost });
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].challenger == 1);
    // Nothing else clears the margin: nothing.
    CHECK(PlanCombatUpserts(keys, { 3.04, 2.5 }, fits, 1.0, 1, 0.0, page, { magicka, frost }).empty());
    // A covered key asks no lead, but still no repeat.
    const std::vector<std::optional<UpsertKey>> covered{ Covered(3.0), std::nullopt };
    picks = PlanCombatUpserts(covered, { 3.04, 0.2 }, fits, 1.0, 1, 0.0, page, { magicka, frost });
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].challenger == 1);
    // One plan of several picks: a pick's answer counts for the next. Two
    // magicka potions, two open keys: one potion lands, then Ice Spike.
    const std::vector<std::optional<UpsertKey>> two{ Held(1.0), Held(0.9) };
    const std::vector<std::vector<bool>> all{ { true, true, true }, { true, true, true } };
    picks = PlanCombatUpserts(two, { 3.0, 2.9, 2.5 }, all, 1.0, 2, 0.0, { kNoAnswer, kNoAnswer },
        { magicka, magicka, frost });
    REQUIRE(picks.size() == 2);
    CHECK(picks[0].challenger == 0);
    CHECK(picks[1].challenger == 2);
}

TEST_CASE("combat upsert: a key that changes in a fight takes the best item that repeats no answer (0.24.42)")
{
    // 2026-11-29 14:17:19: a Remembrance hold ended on key 7 and the key took
    // a Restore Magicka potion while key 1 showed Restore Magicka (Good).
    const int magicka = 54;
    const int fire = 82;
    const std::vector<int> page{ kNoAnswer, magicka, fire, magicka };   // key 3 is the changing key
    // Options: another magicka potion, a fire resist (on key 2), Ice Spike.
    std::vector<RefillOption> options{ { 3.6, magicka }, { 3.4, fire }, { 2.1, kNoAnswer }, { 2.9, 61 } };
    auto pick = PickOneAnswerRefill(page, 3, options);
    REQUIRE(pick.has_value());
    CHECK(*pick == 3);
    // Its own answer on its own key does not count: a key alone with an answer may take it.
    const std::vector<int> alone{ kNoAnswer, kNoAnswer, kNoAnswer, magicka };
    pick = PickOneAnswerRefill(alone, 3, options);
    REQUIRE(pick.has_value());
    CHECK(*pick == 0);
    // Nothing that fits: nullopt (the key keeps what it was given).
    const std::vector<RefillOption> none{ { 3.6, magicka }, { kInf * -1.0, kNoAnswer } };
    CHECK_FALSE(PickOneAnswerRefill(page, 3, none).has_value());
    CHECK_FALSE(PickOneAnswerRefill(page, 3, {}).has_value());
    // The floor (the page's weakest ordinary item): Ice Spike at 2.9 clears
    // 2.5; at 3.0 nothing does and the key keeps what it was given.
    pick = PickOneAnswerRefill(page, 3, options, 2.5);
    REQUIRE(pick.has_value());
    CHECK(*pick == 3);
    CHECK_FALSE(PickOneAnswerRefill(page, 3, options, 3.0).has_value());
}

TEST_CASE("combat upsert: a skip comes at least the floor after the page's last change (0.24.41)")
{
    const double b = 1.0;
    Page page;
    page.keys = { { 0x1, "Ice Shiv", 0.6, false }, { 0x2, "Telepathic Instinct", 0.3, false },
        { 0x3, "Staff", 0.7, false } };
    page.Run(1000.0, { { 0x4, "Ice Shiv II", 2.2, false } }, b, 10000.0, 3.0);
    REQUIRE(page.changes == 1);
    const std::vector<Page::Key> burst{ { 0x9, "pad", -9.0, false }, { 0x5, "Fire Shell", 4.34, false },
        { 0x9, "pad", -9.0, false } };
    page.Run(1700.0, burst, b, 10000.0, 3.0);
    CHECK(page.changes == 1);
    page.Run(1000.0 + kCombatUpsertSkipFloorMs, burst, b, 10000.0, 3.0);
    CHECK(page.changes == 2);
    // The next big lead waits the floor again, from the skip.
    const std::vector<Page::Key> second{ { 0x9, "pad", -9.0, false }, { 0x9, "pad", -9.0, false },
        { 0x6, "Ghostblade", 4.0, false } };
    page.Run(2500.0, second, b, 10000.0, 3.0);
    CHECK(page.changes == 2);
    page.Run(3000.0, second, b, 10000.0, 3.0);
    CHECK(page.changes == 3);
}

TEST_CASE("combat upsert: two keys clearing the margin at once change one at a time")
{
    const double b = 1.0;
    Page page;
    page.keys = { { 0x1, "Old 1", -2.0, true }, { 0x2, "Old 2", -2.0, true } };
    const std::vector<Page::Key> wanted{ { 0x3, "New 3", 1.0, true }, { 0x4, "New 4", 1.0, true } };
    page.Run(1000.0, wanted, b, 10000.0);
    CHECK(page.changes == 1);
    page.Run(1100.0, wanted, b, 10000.0);       // inside the page spacing
    CHECK(page.changes == 1);
    page.Run(1000.0 + kCombatUpsertPageSpacingMs, wanted, b, 10000.0);
    CHECK(page.changes == 2);
}

// =============================================================================
// 0.24.68: the class cap in a fight (UpsertClassCap). The 2026-12-16 19:19
// fight: upserts put a poison or an oil on all eight keys at raw leads of
// 1.01-1.63, each a different answer.
// =============================================================================

namespace
{
    constexpr int kPoison = 1;
    constexpr int kWeapon = 2;
    constexpr double kLn2 = 0.69314718055994531;

    // A page of eight Regular keys: key 0 the bow (kWeapon, `bowScore`), keys
    // 1..`poisons` poisons scoring 2.0, the rest one class each (3, 4, ...).
    struct CapPage
    {
        std::vector<std::optional<UpsertKey>> keys;
        UpsertClassCap cap;
    };

    CapPage PoisonPage(std::size_t poisons, double bowScore, float discount = 0.5f)
    {
        CapPage p;
        p.cap.discount = discount;
        p.cap.freePerClass = 3;
        for (std::size_t k = 0; k < 8; ++k) {
            const bool bow = k == 0;
            const bool poison = !bow && k <= poisons;
            const double s = bow ? bowScore : 2.0;
            p.keys.push_back(bow ? Held(s) : std::nullopt);   // only the bow's key is open
            p.cap.keyClasses.push_back(bow ? kWeapon : poison ? kPoison : static_cast<int>(k) + 2);
            p.cap.keyScores.push_back(s);
            p.cap.regular.push_back(true);
        }
        return p;
    }
}

TEST_CASE("combat upsert: class cap terms count the other keys (0.24.68)")
{
    UpsertClassCap cap;
    cap.discount = 0.5f;
    cap.freePerClass = 3;
    cap.regular.assign(5, true);
    const std::vector<int> classes{ kPoison, kPoison, kPoison, kPoison, kWeapon };
    const std::vector<SlotScore> scores{ 4.0, 3.0, 2.0, 1.0, 0.0 };
    // A challenger poison on key 4 sees four poisons: two steps past three free.
    CHECK(UpsertChallengerCap(cap, classes, 4, kPoison) == doctest::Approx(-2.0 * kLn2));
    // On key 0, the key it takes does not count: three others, one step.
    CHECK(UpsertChallengerCap(cap, classes, 0, kPoison) == doctest::Approx(-kLn2));
    CHECK(UpsertChallengerCap(cap, classes, 4, kWeapon) == 0.0);
    CHECK(UpsertChallengerCap(cap, classes, 4, -1) == 0.0);   // no class
    // The items on the keys: by rank in their class, as the hold ranks holders.
    CHECK(UpsertHolderCap(cap, classes, scores, 0) == 0.0);
    CHECK(UpsertHolderCap(cap, classes, scores, 2) == 0.0);
    CHECK(UpsertHolderCap(cap, classes, scores, 3) == doctest::Approx(-kLn2));
    CHECK(UpsertHolderCap(cap, classes, scores, 4) == 0.0);
    // Equal scores: the lower key ranks first.
    const std::vector<SlotScore> flat(5, 1.0);
    CHECK(UpsertHolderCap(cap, classes, flat, 0) == 0.0);
    CHECK(UpsertHolderCap(cap, classes, flat, 3) == doctest::Approx(-kLn2));
    // A key with a job pays nothing, and neither does anything with the cap off.
    cap.regular[3] = false;
    CHECK(UpsertHolderCap(cap, classes, scores, 3) == 0.0);
    CHECK(UpsertChallengerCap(cap, classes, 3, kPoison) == 0.0);
    cap.regular[3] = true;
    cap.discount = 1.0f;
    CHECK(UpsertHolderCap(cap, classes, scores, 3) == 0.0);
    CHECK(UpsertChallengerCap(cap, classes, 4, kPoison) == 0.0);
}

TEST_CASE("combat upsert: the 19:19 fight's swaps under the class cap (0.24.68)")
{
    const double m = 1.0;
    const std::vector<std::vector<bool>> fits(8, std::vector<bool>{ true });
    const std::vector<int> noAnswers;
    const auto plan = [&](const CapPage& p, double challenger, bool withCap) {
        UpsertClassCap cap = p.cap;
        cap.challengerClasses = { kPoison };
        return PlanCombatUpserts(p.keys, { challenger }, fits, m, 1, 0.0, noAnswers, noAnswers,
            withCap ? cap : UpsertClassCap{});
    };

    SUBCASE("19:19:38 Battleaxe -> Poison of Soul Trap, +1.63, two poisons shown: free, lands")
    {
        const auto p = PoisonPage(2, 0.0);
        const auto picks = plan(p, 1.63, true);
        REQUIRE(picks.size() == 1);
        CHECK(picks[0].lead == doctest::Approx(1.63));
        CHECK(picks[0].challengerCap == 0.0);
        CHECK(picks[0].keyCap == 0.0);
    }
    SUBCASE("19:19:41 Bow -> Damage Stamina, +1.59, three poisons shown: +0.90, held")
    {
        const auto p = PoisonPage(3, 0.0);
        CHECK(plan(p, 1.59, false).size() == 1);   // what the game did
        CHECK(plan(p, 1.59, true).empty());
    }
    SUBCASE("19:20:42 Bow -> Poison of Silence, +1.02, seven poisons shown: -3.47, held")
    {
        const auto p = PoisonPage(7, 0.0);
        CHECK(plan(p, 1.02, false).size() == 1);
        CHECK(plan(p, 1.02, true).empty());
        // It would need a raw lead past 1 + 5 ln 2.
        const auto far = plan(p, 1.0 + 5.0 * kLn2 + 0.01, true);
        REQUIRE(far.size() == 1);
        CHECK(far[0].challengerCap == doctest::Approx(-5.0 * kLn2));
    }
    SUBCASE("a key with a job is not capped")
    {
        auto p = PoisonPage(7, 0.0);
        p.cap.regular[0] = false;
        CHECK(plan(p, 1.02, true).size() == 1);
    }
}

TEST_CASE("combat upsert: a capped key asks its best challenger after the cap (0.24.68)")
{
    // Key 0 a weapon at 0.0, three poisons on other keys. A fourth poison at
    // 3.0 caps to 2.31; a scroll (class 99) at 2.5 now comes first and takes the key.
    auto p = PoisonPage(3, 0.0);
    p.cap.challengerClasses = { kPoison, 99 };
    const std::vector<SlotScore> challengers{ 3.0, 2.5 };
    const std::vector<std::vector<bool>> fits(8, std::vector<bool>{ true, true });
    const auto raw = PlanCombatUpserts(p.keys, challengers, fits, 1.0);
    REQUIRE(raw.size() == 1);
    CHECK(raw[0].challenger == 0);
    const auto capped = PlanCombatUpserts(p.keys, challengers, fits, 1.0, 1, 0.0, {}, {}, p.cap);
    REQUIRE(capped.size() == 1);
    CHECK(capped[0].challenger == 1);
    CHECK(capped[0].score == doctest::Approx(2.5));
    CHECK(capped[0].lead == doctest::Approx(2.5));

    // A covered key takes the best after the cap too, with no lead asked.
    p.keys[0] = UpsertKey{ 5.0, true };
    const auto covered = PlanCombatUpserts(p.keys, challengers, fits, 1.0, 1, 0.0, {}, {}, p.cap);
    REQUIRE(covered.size() == 1);
    CHECK(covered[0].challenger == 1);
    CHECK(covered[0].covered);
}

TEST_CASE("combat upsert: the item on the key holds at its capped score (0.24.68)")
{
    // Four poisons on keys 0-3; key 3, the weakest (1.0), ranks fourth in its
    // class and holds at 1.0 - ln 2. A scroll at 1.5 leads by 0.5 raw, 1.19
    // after the cap: it takes the key.
    UpsertClassCap cap;
    cap.discount = 0.5f;
    cap.freePerClass = 3;
    cap.keyClasses = { kPoison, kPoison, kPoison, kPoison };
    cap.keyScores = { 4.0, 3.0, 2.0, 1.0 };
    cap.regular.assign(4, true);
    cap.challengerClasses = { 99 };
    const std::vector<std::optional<UpsertKey>> keys{ std::nullopt, std::nullopt, std::nullopt, Held(1.0) };
    const std::vector<std::vector<bool>> fits(4, std::vector<bool>{ true });
    CHECK(PlanCombatUpserts(keys, { 1.5 }, fits, 1.0).empty());
    const auto picks = PlanCombatUpserts(keys, { 1.5 }, fits, 1.0, 1, 0.0, {}, {}, cap);
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].keyCap == doctest::Approx(-kLn2));
    CHECK(picks[0].lead == doctest::Approx(0.5 + kLn2));

    // A poison for a poison: the key it takes does not count for the
    // challenger (three others: one step) and the item on it pays one step
    // too, so the raw lead decides.
    cap.challengerClasses = { kPoison };
    CHECK(PlanCombatUpserts(keys, { 1.9 }, fits, 1.0, 1, 0.0, {}, {}, cap).empty());
    CHECK(PlanCombatUpserts(keys, { 2.1 }, fits, 1.0, 1, 0.0, {}, {}, cap).size() == 1);
}

TEST_CASE("combat upsert: a pick's class counts for the picks after it (0.24.68)")
{
    // Two open keys of other classes, two poisons already shown: the first
    // poison lands free (the third), the second would be the fourth.
    UpsertClassCap cap;
    cap.discount = 0.5f;
    cap.freePerClass = 3;
    cap.keyClasses = { 5, 6, kPoison, kPoison };
    cap.keyScores = { 0.0, 0.0, 2.0, 2.0 };
    cap.regular.assign(4, true);
    cap.challengerClasses = { kPoison, kPoison };
    const std::vector<std::optional<UpsertKey>> keys{ Held(0.0), Held(0.0), std::nullopt, std::nullopt };
    const std::vector<std::vector<bool>> fits(4, std::vector<bool>{ true, true });
    const std::vector<SlotScore> challengers{ 1.5, 1.4 };
    CHECK(PlanCombatUpserts(keys, challengers, fits, 1.0).size() == 2);
    const auto picks = PlanCombatUpserts(keys, challengers, fits, 1.0, 8, 0.0, {}, {}, cap);
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].challenger == 0);
}

TEST_CASE("combat upsert: the class cap off plans as before (0.24.68)")
{
    auto p = PoisonPage(7, 0.0, 1.0f);
    p.cap.challengerClasses = { kPoison, kPoison };
    const std::vector<SlotScore> challengers{ 1.02, 3.0 };
    const std::vector<std::vector<bool>> fits(8, std::vector<bool>{ true, true });
    const auto off = PlanCombatUpserts(p.keys, challengers, fits, 1.0, 8, 0.0, {}, {}, p.cap);
    const auto none = PlanCombatUpserts(p.keys, challengers, fits, 1.0);
    REQUIRE(off.size() == none.size());
    for (std::size_t i = 0; i < off.size(); ++i) {
        CHECK(off[i].key == none[i].key);
        CHECK(off[i].challenger == none[i].challenger);
        CHECK(off[i].lead == none[i].lead);
    }
}

TEST_CASE("combat upsert: a discount of 0 shuts a class out past its free keys (0.24.68)")
{
    // The item on key 0 is its class's fourth: the page would not show it,
    // so any finite challenger takes the key. A challenger that would be its
    // class's fourth never does.
    UpsertClassCap cap;
    cap.discount = 0.0f;
    cap.freePerClass = 3;
    cap.keyClasses = { kPoison, kPoison, kPoison, kPoison };
    cap.keyScores = { 1.0, 2.0, 2.0, 2.0 };
    cap.regular.assign(4, true);
    const std::vector<std::optional<UpsertKey>> keys{ Held(1.0), std::nullopt, std::nullopt, std::nullopt };
    const std::vector<std::vector<bool>> fits(4, std::vector<bool>{ true });
    cap.challengerClasses = { 99 };
    const auto picks = PlanCombatUpserts(keys, { 0.5 }, fits, 1.0, 1, 0.0, {}, {}, cap);
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].lead == kInf);
    cap.challengerClasses = { kPoison };
    CHECK(PlanCombatUpserts(keys, { 50.0 }, fits, 1.0, 1, 0.0, {}, {}, cap).empty());
}

TEST_CASE("combat upsert: a shut-out key waits out the page's spacing, as a covered key does (0.24.68)")
{
    UpsertClassCap cap;
    cap.discount = 0.0f;
    cap.freePerClass = 3;
    cap.keyClasses = { kPoison, kPoison, kPoison, kPoison };
    cap.keyScores = { 1.0, 2.0, 2.0, 2.0 };
    cap.regular.assign(4, true);
    cap.challengerClasses = { 99 };
    const std::vector<std::optional<UpsertKey>> keys{ Held(1.0), std::nullopt, std::nullopt, std::nullopt };
    const std::vector<std::vector<bool>> fits(4, std::vector<bool>{ true });
    CHECK(PlanCombatUpserts(keys, { 0.5 }, fits, 1.0, 1, /*requiredLead=*/3.0, {}, {}, cap).empty());
    CHECK(PlanCombatUpserts(keys, { 0.5 }, fits, 1.0, 1, 0.0, {}, {}, cap).size() == 1);
}

TEST_CASE("combat upsert: a pinned or wildcard item counts ahead of the item on the key (0.24.68)")
{
    // Two poisons at 2.0, a wildcard poison the game passes at +inf (its own
    // score is low), the open poison at 1.0: the fourth of its class.
    UpsertClassCap cap;
    cap.discount = 0.5f;
    cap.freePerClass = 3;
    cap.keyClasses = { kPoison, kPoison, kPoison, kPoison };
    cap.regular.assign(4, true);
    cap.keyScores = { 2.0, 2.0, kInf, 1.0 };
    CHECK(UpsertHolderCap(cap, cap.keyClasses, cap.keyScores, 3) == doctest::Approx(-kLn2));
    cap.keyScores = { 2.0, 2.0, -1.0, 1.0 };   // its raw score: not counted
    CHECK(UpsertHolderCap(cap, cap.keyClasses, cap.keyScores, 3) == 0.0);
}
