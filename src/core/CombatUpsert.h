#pragma once

// Combat upsert (fCombatChallengerMargin, fCombatWantedSec, fCombatUpsertCooldownSec): the one
// way a recommendation that merely scores better takes a combat-locked key.
//
// The combat freeze (0.23.37) cut page-0 changes in combat from 34-60 a minute
// to about 9 (2026-10-11 12:05-13:27 log), but made it absolute: an item far
// better than the one on a frozen key waited for the end of the fight. The
// upsert lets it through when the gap is wide.
//
// Measured against the item ON the key, never against the allocator's own
// seating: behind the locks the allocator keeps reshuffling its seats (48
// [Hold] give-ways in 200 s at margins of 0.4-0.9), and following that would
// bring the churn back.
//
// The rule (0.24.29; the game side is SlotLocker::ApplyCombatUpserts). One line:
//   s(challenger) - s(item on the key) > fCombatChallengerMargin   (1.0; below 0 = off)
// and the challenger has been wanted -- on the memoryless page (this run's
// ranking alone, core/SlotAllocStateless.h) and on no key -- for
// fCombatWantedSec (1.5 s) without a break (CombatWantedClock below).
//
// A key whose item an active-buff filter dropped this run (the Resist Fire
// just drunk, its buff now running: the need it answers is covered) has no
// score this run, only the one it was locked on. Measured against that, a
// covered key would hold the answer to a need that is gone; so a covered key
// takes any challenger past the wanted clock, ahead of the keys that need a
// lead. The same for a spell for someone else dropped because no ally is in
// the crosshair (no_ally_aimed, 0.24.31) or none is near (no_follower: the
// follower died or fell behind): the one it was for is out of view, and its
// "on Self" twin is the buff; and for skill gear whose weapon has been out of
// hand for 2 s, or the armour it took off with that weapon out again
// (skill_not_in_hand, 0.24.64) (Core::Filter::FreesCombatKey).
// Every other filter that drops a key's item (it cannot be afforded, it
// is equipped, on cooldown just after use, a heal at full health) says the
// player used it or will want it back in a moment: those keys keep the score
// they were locked on.
//
// Why (2026-11-09, LoreRim): the line before it was the challenger rule at
// fCombatChallengerConfidence 0.995, z 2.576 x sigma_Delta. With sd 2-3 on
// both items it asked a lead of about 7, so the freeze held keys on items
// ranked 45th-167th through whole fights (an answer such as Resist Fire got
// no key until the fight ended), and every patch on it -- stale keys at 0.8,
// then 0.95, once per key per fight -- either churned (21 changes in 2 min) or
// held (all 8 swaps spent in 23 s, then nothing could take a key). A replay of
// that evening's 31 fights put this rule at about 8.5 changes a minute (the
// freeze was tuned to about 9), a median wait of 4.4 s from wanted to shown,
// and no press on an item it had already moved. The wanted clock is what
// keeps the churn down: half of the items the memoryless page names stop
// being named within a second or two.
//
// An item an upsert displaced may come back once it has been off its key for
// UpsertRecentMs, has been wanted again for fCombatWantedSec (its clock starts
// when it leaves the key: time wanted while shown does not count), and beats
// the key's item by the margin: the fight's context changed, not a flicker.
//
// Each key is asked about its best fitting challenger only: under one fixed
// line a lower score cannot clear what the best one missed.
//
// Which ready challenger goes first (0.24.41; the user, 2026-11-19 / -28:
// "the combat freeze queues an obvious winner"): the covered keys first, then
// the challenger the ranking wants most -- the higher score -- and only then
// the wider lead. By lead alone, a Fortify Jump potion (2.65) replacing a
// Steel Sword (0.68) went ahead of Featherfall (2.69, the #1) replacing a
// scroll (1.13), and a second jump potion after it: Featherfall waited 7.6 s
// at a cliff (2026-11-28 21:01:21-29).
//
// A lead of fCombatUpsertSkipSpacingLead or more (3.0: twenty times likelier
// to be the pick; off at 0 or at or under the margin) does not wait out the page's
// spacing (0.24.41). Everything else still holds: the wanted clock, one change
// per run, press grace, the per-key cooldown, the wheel. Healing Hands led its
// key by +6.57 with the follower badly hurt and waited 2.6 s behind a resist
// potion's upsert (2026-11-19 14:38:06-09). A covered key takes no lead, so
// it waits out the spacing.
//
// A skip comes at least kCombatUpsertSkipFloorMs after the page's last
// upsert (0.24.41; other changes -- an override, a refill -- only hold the
// run they happen in).
//
// One answer per page in a fight (0.24.42): an item's answer is the first
// specific effect among its explanation terms (AnswerOf: resist_fire,
// restore_magicka, restore_health_other; a weapon or a descriptor column
// such as kind_spell is none). No challenger takes a key while another key
// shows its answer -- the key it replaces does not count, so a stronger
// resist may replace a weaker one -- and the key asks its next fitting
// challenger instead. A key that changes for another reason in a fight (an
// override or a Remembrance hold ending, a dedup refill) takes the best item
// that does not repeat another key's answer (PickOneAnswerRefill), wanted
// for fCombatWantedSec and scoring no lower than the page's weakest ordinary
// item; of two keys changing to one answer the better keeps its item, and a
// key that did not change is refilled too when it repeats one at the fight's
// start, or an override's at any time (OneAnswerChecks; the key already shown
// keeps it over a newcomer). Gear (a
// weapon, staff, ammo, apparel, a torch) has no answer, enchanted or not. An
// override's key counts: the effect its condition asks for, else its item's
// terms from this run's ranking; a Remembrance item this run did not rank,
// its largest specific effect (AnswerOfCap). One cast at someone else is
// another answer than the same effect on the player (AnswerAtOthers). Against a
// fire mage on 2026-11-29 the page held three or four fire resists (Fire
// Shell on Self, two Resist Fire potions, Fire Shell on Target) and two or
// three magicka potions, none of them pressed.
//
// The class cap in a fight (0.24.68, UpsertClassCap): on a Regular key both
// scores are weighed after the class cap, as the page fill and the hold weigh
// them (the first iClassFreeSlots of a class free, then + ln d each). Before
// it the upsert compared raw scores, and on 2026-12-16 (19:19-19:20) it put a
// poison or an oil on all eight keys, each a different answer.
//
// Never on a key that
//   - is not combat-locked;
//   - shows an override or Remembrance ("Swap Back") item, or has an active
//     Remembrance hold of its own, shown there or not;
//   - the allocator wants for an override or Remembrance item this run (it is
//     about to take the key: an upsert first would be two changes);
//   - shows a wildcard (an exploration pick scores low by design);
//   - is inside press grace: changed less than fPressGraceMs ago, or pressed
//     less than max(fPressGraceMs, the press floor) ago -- the floor covers
//     the double-tap window and the hold threshold, so a pending tap or hold
//     never acts on an upsert even with fPressGraceMs = 0;
//   - took an upsert less than fCombatUpsertCooldownSec ago;
// and never while the Wheeler wheel is open (only urgent override entries
// write into an open wheel). The new item is combat-locked like any other.
//
// Never a challenger: an item an upsert displaced this fight, or one that
// left any key less than max(fCombatUpsertCooldownSec, the page spacing) ago
// (CombatUpsertMemory), or one leaving a key this very run. Without that a
// displaced item could upsert the key it "belongs" on -- the home-key move the
// combat lock defers to the end of the fight, back as two changes (verifier,
// PR #208). And at most one upsert per page per run, kCombatUpsertPageSpacingMs
// apart; none in a run where any key of the page changes (one visible change
// per run -- the caller checks it before the per-key gate, which is why the
// gate has no "changing" case); and none less than max(fPressGraceMs, the
// press floor) after the Wheeler wheel closes (WheelClosedRecently): the
// widget comes back then and the player reaches for a key.
//
// Pure (the standard library), host-tested in tests/core/CombatUpsertTests.cpp.

#include "core/EffectColumns.h"
#include "core/SlotScoreMath.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Huginn::Core
{
    /// The challenger beats the frozen item by more than `margin`
    /// (fCombatChallengerMargin). Never for a non-finite score on either side
    /// (an unranked row, a pinned sentinel) or a margin below 0 or not finite
    /// (the upsert off).
    [[nodiscard]] inline bool CombatUpsertBeats(SlotScore challenger, SlotScore frozen, double margin) noexcept
    {
        if (!std::isfinite(challenger) || !std::isfinite(frozen) || !(margin >= 0.0) || !std::isfinite(margin)) {
            return false;
        }
        return ScoreExceedsByMargin(challenger, frozen, margin);
    }

    /// fCombatUpsertSkipSpacingLead's default (0.24.41): a lead this wide
    /// lands inside the page's spacing.
    inline constexpr double kDefaultSkipSpacingLead = 3.0;

    /// The lead that skips the page's spacing: fCombatUpsertSkipSpacingLead;
    /// 0 (off) for a value not above 0, not finite, a margin that turns the
    /// upsert off, or a value at or under the margin (review of #263: every
    /// upsert would skip, and a margin raised to calm the keys would change
    /// them every second).
    [[nodiscard]] inline double SkipSpacingLead(double skipLead, double margin) noexcept
    {
        if (!(skipLead > 0.0) || !std::isfinite(skipLead) || !(margin >= 0.0) || !std::isfinite(margin)) return 0.0;
        return skipLead > margin ? skipLead : 0.0;
    }

    /// At most one upsert per page per this long (and one per run). Several
    /// keys can clear the margin on the same run -- a context flip re-scores
    /// the page at once -- and each arrival is a change the player has to read;
    /// 3 s spaces them past the 600 ms press grace and the 300 ms double-tap
    /// window with room to look. The replay of the 2026-10-11 log puts the
    /// rate near two a minute, so the spacing bites only on such bursts.
    inline constexpr double kCombatUpsertPageSpacingMs = 3000.0;

    /// A skip of the spacing (SkipSpacingLead) comes at least this long after
    /// the page's last upsert (0.24.41): two skips 1.2 s apart were two keys
    /// changing almost at once. Other changes of the page hold only their own
    /// run (one visible change per run).
    inline constexpr double kCombatUpsertSkipFloorMs = 1000.0;

    /// The shortest a press keeps its key from an upsert, whatever
    /// fPressGraceMs says (0 included): the longer of the input handler's
    /// default double-tap window (300 ms, from key up) and hold threshold
    /// (400 ms, from key down), plus one 100 ms update tick. The input handler
    /// asks for longer when its own settings are longer (SlotLocker::NoteKeyPress).
    inline constexpr double kCombatUpsertPressFloorMs = 500.0;

    enum class CombatUpsertGate : uint8_t
    {
        Open,
        Off,              ///< fCombatChallengerMargin below 0 (the upsert off)
        NotCombatLocked,  ///< the key holds no combat lock
        WheelOpen,        ///< the Wheeler wheel is open
        Pinned,           ///< the key shows an override or Remembrance item
        WantedPinned,     ///< the allocator wants an override or Remembrance item on this key
        RemembranceHold,  ///< an active Remembrance hold belongs to or is shown on this key
        Wildcard,         ///< the key shows a wildcard
        PressGrace,       ///< pressed or changed too recently
        Cooldown,         ///< upserted less than fCombatUpsertCooldownSec ago
    };

    struct CombatUpsertGateInput
    {
        bool enabled = false;          ///< fCombatChallengerMargin >= 0
        bool combatLocked = false;     ///< in combat and the key holds a combat lock
        bool wheelOpen = false;
        bool shownPinned = false;      ///< the key shows an override or Remembrance item
        bool wantedPinned = false;     ///< this run's allocator pick for the key is an override / Remembrance item
        bool remembranceHold = false;  ///< an active hold belongs to or is shown on this key
        bool shownWildcard = false;
        double graceMs = 0.0;          ///< fPressGraceMs; <= 0 = no grace on a change
        double pressFloorMs = kCombatUpsertPressFloorMs;  ///< a press holds the key at least this long
        double sincePressMs = -1.0;    ///< since the player last pressed the key; < 0 = never
        double sinceShownMs = -1.0;    ///< since the key's shown item last changed; < 0 = never
        double cooldownMs = 0.0;       ///< fCombatUpsertCooldownSec in ms; <= 0 = no cooldown
        double sinceUpsertMs = -1.0;   ///< since the key's last upsert; < 0 = never
    };

    [[nodiscard]] constexpr CombatUpsertGate DecideCombatUpsertGate(const CombatUpsertGateInput& in) noexcept
    {
        if (!in.enabled) return CombatUpsertGate::Off;
        if (!in.combatLocked) return CombatUpsertGate::NotCombatLocked;
        if (in.wheelOpen) return CombatUpsertGate::WheelOpen;
        if (in.shownPinned) return CombatUpsertGate::Pinned;
        if (in.wantedPinned) return CombatUpsertGate::WantedPinned;
        if (in.remembranceHold) return CombatUpsertGate::RemembranceHold;
        if (in.shownWildcard) return CombatUpsertGate::Wildcard;
        const double pressMs = in.graceMs > in.pressFloorMs ? in.graceMs : in.pressFloorMs;
        if ((in.sincePressMs >= 0.0 && in.sincePressMs < pressMs) ||
            (in.graceMs > 0.0 && in.sinceShownMs >= 0.0 && in.sinceShownMs < in.graceMs)) {
            return CombatUpsertGate::PressGrace;
        }
        if (in.cooldownMs > 0.0 && in.sinceUpsertMs >= 0.0 && in.sinceUpsertMs < in.cooldownMs) {
            return CombatUpsertGate::Cooldown;
        }
        return CombatUpsertGate::Open;
    }

    /// How long until a key the gate closed on time alone opens (0.24.29,
    /// review of PR #254): 0 when it is open; for PressGrace and Cooldown the
    /// time until the press, the change and the upsert are all far enough
    /// behind; +inf for any other gate (it opens on an event, not a time).
    [[nodiscard]] constexpr double CombatUpsertGateWaitMs(const CombatUpsertGateInput& in) noexcept
    {
        const auto gate = DecideCombatUpsertGate(in);
        if (gate == CombatUpsertGate::Open) return 0.0;
        if (gate != CombatUpsertGate::PressGrace && gate != CombatUpsertGate::Cooldown) {
            return std::numeric_limits<double>::infinity();
        }
        double wait = 0.0;
        const double pressMs = in.graceMs > in.pressFloorMs ? in.graceMs : in.pressFloorMs;
        if (in.sincePressMs >= 0.0 && in.sincePressMs < pressMs && pressMs - in.sincePressMs > wait) {
            wait = pressMs - in.sincePressMs;
        }
        if (in.graceMs > 0.0 && in.sinceShownMs >= 0.0 && in.sinceShownMs < in.graceMs &&
            in.graceMs - in.sinceShownMs > wait) {
            wait = in.graceMs - in.sinceShownMs;
        }
        if (in.cooldownMs > 0.0 && in.sinceUpsertMs >= 0.0 && in.sinceUpsertMs < in.cooldownMs &&
            in.cooldownMs - in.sinceUpsertMs > wait) {
            wait = in.cooldownMs - in.sinceUpsertMs;
        }
        return wait;
    }

    /// No upsert this soon after the Wheeler wheel closed: the widget is back
    /// and the player reaches for a key, so a challenger that waited behind
    /// the open wheel must not land in the first run after it. `sinceCloseMs`
    /// < 0 = the wheel has not closed (since the last reset).
    [[nodiscard]] constexpr double WheelCloseHoldMs(double graceMs) noexcept
    {
        return graceMs > kCombatUpsertPressFloorMs ? graceMs : kCombatUpsertPressFloorMs;
    }

    [[nodiscard]] constexpr bool WheelClosedRecently(double sinceCloseMs, double graceMs) noexcept
    {
        return sinceCloseMs >= 0.0 && sinceCloseMs < WheelCloseHoldMs(graceMs);
    }

    /// A key open to an upsert: the score of the item on it, and whether an
    /// active-buff filter dropped that item this run (its need is covered).
    struct UpsertKey
    {
        SlotScore score = kUnrankedScore;
        bool covered = false;
    };

    struct CombatUpsertPick
    {
        std::size_t key = 0;          ///< index into `keys`
        std::size_t challenger = 0;   ///< index into `challengers`
        double lead = 0.0;            ///< s(challenger) - s(item on the key), both after the class cap
        bool covered = false;         ///< the key's item's need was covered: no lead asked
        SlotScore score = kUnrankedScore;   ///< the challenger's score after the class cap
        SlotScore challengerCap = 0.0;      ///< 0.24.68: the challenger's class cap term (<= 0)
        SlotScore keyCap = 0.0;             ///< 0.24.68: the class cap term of the item on the key (<= 0)
    };

    /// 0.24.68: the class cap in a fight (SlotClassCap; the page fill's
    /// arithmetic, ClassCapTerm). An upsert compares two scores; without the
    /// cap a fourth, fifth, eighth poison came at full score, and on
    /// 2026-12-16 (19:19-19:20) upserts put a poison or an oil on all eight
    /// keys at leads of 1.01-1.63: Damage Stamina over the bow with three
    /// poisons already shown (cap -0.69, lead +0.90 after it), Silence with
    /// seven (-3.47). One answer per page did not catch them: frost, shock,
    /// paralysis and silence are different answers.
    ///
    /// On a Regular key both sides are weighed as the hold's give-way weighs
    /// them (core/SlotAllocCore.h):
    ///   - the challenger at ClassCapTerm(discount, free, the items of its
    ///     class on the page's other keys): the key it would take does not
    ///     count, so a poison replacing a poison pays for the others only;
    ///   - the item on the key at ClassCapTerm(discount, free, the items of
    ///     its class on other keys that rank above it: a higher score, or an
    ///     equal one on a lower key), as the hold ranks its holders (the
    ///     game passes +inf for a pinned or wildcard item, which the hold
    ///     counts ahead of every holder whatever it scores): a crowd
    ///     that formed before the cap applied does not keep its members at
    ///     full score.
    /// Every non-empty key counts, an override's and a pinned item's too (the
    /// fill counts them); a key with a job (not Regular) pays nothing, as in
    /// the fill. Each key's challengers are asked in the order of their capped
    /// score, so a key passes a capped poison for the best item of another
    /// class. Off (discount 1, or no classes given): the plain comparison.
    struct UpsertClassCap
    {
        float discount = 1.0f;                  ///< fClassRepeatDiscount; 1 = off
        std::uint32_t freePerClass = 0;         ///< iClassFreeSlots
        std::vector<int> keyClasses;            ///< the class of the item on each key of the page; < 0 none
        std::vector<SlotScore> keyScores;       ///< the score of the item on each key (a pinned item: +inf)
        std::vector<bool> regular;              ///< the key is Regular: the cap applies on it
        std::vector<int> challengerClasses;     ///< each challenger's class; < 0 none

        [[nodiscard]] bool Active() const noexcept { return ClassCapActive(discount); }
    };

    /// The class cap term of the item on key `k` (UpsertClassCap): 0 off, on
    /// a key that is not Regular, or for an item with no class.
    [[nodiscard]] inline SlotScore UpsertHolderCap(const UpsertClassCap& cap, const std::vector<int>& classes,
        const std::vector<SlotScore>& scores, std::size_t k) noexcept
    {
        if (!cap.Active() || k >= classes.size() || k >= cap.regular.size() || !cap.regular[k] || classes[k] < 0) {
            return 0.0;
        }
        const SlotScore mine = k < scores.size() ? scores[k] : kUnrankedScore;
        std::uint32_t above = 0;
        for (std::size_t j = 0; j < classes.size(); ++j) {
            if (j == k || classes[j] != classes[k]) continue;
            const SlotScore theirs = j < scores.size() ? scores[j] : kUnrankedScore;
            if (theirs > mine || (theirs == mine && j < k)) ++above;
        }
        return ClassCapTerm(cap.discount, cap.freePerClass, above);
    }

    /// The class cap term of a challenger of class `cls` on key `k`
    /// (UpsertClassCap): its class on the other keys.
    [[nodiscard]] inline SlotScore UpsertChallengerCap(const UpsertClassCap& cap, const std::vector<int>& classes,
        std::size_t k, int cls) noexcept
    {
        if (!cap.Active() || cls < 0 || k >= cap.regular.size() || !cap.regular[k]) return 0.0;
        std::uint32_t shown = 0;
        for (std::size_t j = 0; j < classes.size(); ++j) {
            if (j != k && classes[j] == cls) ++shown;
        }
        return ClassCapTerm(cap.discount, cap.freePerClass, shown);
    }

    /// No answer: an item without a specific effect among its explanation terms.
    inline constexpr int kNoAnswer = -1;

    /// One explanation term: its effect column (an index into the effect
    /// columns; a cross-feature lies past them) and its part of the score.
    struct AnswerTerm
    {
        int col = -1;
        double value = 0.0;
    };

    /// What an item is for in a fight (0.24.42): the column of the first term,
    /// the largest first, that adds to its score and is a specific effect
    /// (Effect::Level::Specific: resist_fire, restore_magicka, damage_health_frost);
    /// kNoAnswer when none is. A family, a modifier, an item feature or a
    /// weapon / armour stat says how, not what: kind_spell or weapon_melee
    /// would make every spell or blade one answer.
    template <class Terms>
    [[nodiscard]] inline int AnswerOf(const Terms& terms) noexcept
    {
        for (const auto& t : terms) {
            const int col = static_cast<int>(t.col);
            if (col < 0 || static_cast<std::size_t>(col) >= Effect::kColumnCount || !(t.value > 0.0)) continue;
            if (Effect::LevelOf(static_cast<Effect::Col>(col)) == Effect::Level::Specific) return col;
        }
        return kNoAnswer;
    }

    /// 0.24.42: the answer of an item with no explanation terms (a pinned item
    /// this run did not rank): its largest specific column in cap(i), the
    /// first on a tie; kNoAnswer when it has none. `cap`: the nonzero columns
    /// as {col, v} (Effect::Cap). Columns do not share a scale (armour points
    /// against restore fractions), so an item with several specific effects
    /// may get a minor one: the last resort, after an override's condition
    /// and the ranking's terms.
    template <class Cap>
    [[nodiscard]] inline int AnswerOfCap(const Cap& cap) noexcept
    {
        int best = kNoAnswer;
        double bestValue = 0.0;
        for (const auto& e : cap) {
            const int col = static_cast<int>(e.col);
            const double v = static_cast<double>(e.v);
            if (col < 0 || static_cast<std::size_t>(col) >= Effect::kColumnCount || !(v > bestValue)) continue;
            if (Effect::LevelOf(static_cast<Effect::Col>(col)) != Effect::Level::Specific) continue;
            best = col;
            bestValue = v;
        }
        return best;
    }

    /// 0.24.42: an answer cast at someone else (a spell whose facets say
    /// TargetsOthers: Fire Shell on Target, Healing Hands) is another answer
    /// than the same effect on the player, as restore_health_other is apart
    /// from restore_health: a Resist Fire potion for the player and Fire Shell
    /// on Target for the follower may share a page. Encoded past the columns.
    [[nodiscard]] constexpr int AnswerAtOthers(int answer) noexcept
    {
        return answer < 0 || static_cast<std::size_t>(answer) >= Effect::kColumnCount
            ? answer : answer + static_cast<int>(Effect::kColumnCount);
    }

    /// An answer's name for the log: its column, "at others" for one cast at
    /// someone else (AnswerAtOthers), "none" for kNoAnswer.
    [[nodiscard]] inline std::string AnswerName(int answer)
    {
        if (answer < 0) return "none";
        const auto n = static_cast<std::size_t>(answer);
        if (n < Effect::kColumnCount) return std::string(Effect::kColumns[n].id);
        if (n < 2 * Effect::kColumnCount) return std::string(Effect::kColumns[n - Effect::kColumnCount].id) + " at others";
        return "?";
    }

    /// 0.24.42: the keys the one-answer refill checks this run, in the order
    /// they settle. A key is checked when it may be refilled (`eligible`: an
    /// ordinary item, not one a page switch or a hold placed) and has an
    /// answer, and it changed this run, or it repeats the answer of an
    /// override (`isOverride`; every run while it does, so an option too new
    /// at first may do a second later), or, on the fight's first run
    /// (`fightStart`), of any other key: a page carried into the fight. The
    /// keys already shown settle first, then the changed ones, the higher
    /// score first in each: of two keys with one answer the one the player has
    /// seen keeps its item over a newcomer, and of two carried into the fight
    /// the better stays.
    ///
    /// Not every run against any key: an item's answer is read from this
    /// run's top terms, which move. Fracture's third term came and went
    /// (combat_regen_ok x damage_health_frost), so it and Ice Spike read as one
    /// answer for a moment, and a key neither had changed was refilled with a
    /// worse item and upserted back 2 to 10 s later (2026-11-30 20:44:42,
    /// 21:00:15). An override's answer comes from its condition and holds; at
    /// the fight's start the wanted clock is empty, so every option is old
    /// enough and one look is enough. Before it, a key that did not change was
    /// checked only against an override, at first only on its arrival: on
    /// 2026-11-30 (12:12:31) Critical Magicka's potion took key 2 while key 8
    /// showed another magicka potion all fight, two repeats with nothing old
    /// enough stayed 12 to 22 s (16:40:24, 16:40:35), and a page carried into
    /// a fight kept its repeats.
    [[nodiscard]] inline std::vector<std::size_t> OneAnswerChecks(const std::vector<int>& keyAnswers,
        const std::vector<bool>& eligible, const std::vector<bool>& changed, const std::vector<double>& scores,
        const std::vector<bool>& isOverride, bool fightStart)
    {
        const std::size_t n = keyAnswers.size();
        const auto at = [](const std::vector<bool>& v, std::size_t i) { return i < v.size() && v[i]; };
        std::vector<std::size_t> out;
        for (std::size_t i = 0; i < n; ++i) {
            if (keyAnswers[i] == kNoAnswer || !at(eligible, i)) continue;
            bool repeats = false;
            for (std::size_t k = 0; k < n && !repeats; ++k) {
                repeats = k != i && keyAnswers[k] == keyAnswers[i] && (fightStart || at(isOverride, k));
            }
            if (at(changed, i) || repeats) out.push_back(i);
        }
        const auto score = [&scores](std::size_t i) {
            return i < scores.size() && std::isfinite(scores[i]) ? scores[i] : -std::numeric_limits<double>::infinity();
        };
        std::stable_sort(out.begin(), out.end(), [&](std::size_t a, std::size_t b) {
            if (at(changed, a) != at(changed, b)) return !at(changed, a);
            return score(a) > score(b);
        });
        return out;
    }

    /// Whether a key other than `key` shows an item with the answer `answer`
    /// (the effect column of its explanation term; kNoAnswer never matches).
    /// `keyAnswers[k]`: the answer of the item on key k, every key of the
    /// page, open to an upsert or not.
    [[nodiscard]] inline bool AnsweredOnAnotherKey(const std::vector<int>& keyAnswers, std::size_t key,
        int answer) noexcept
    {
        if (answer < 0) return false;
        for (std::size_t k = 0; k < keyAnswers.size(); ++k) {
            if (k != key && keyAnswers[k] == answer) return true;
        }
        return false;
    }

    /// Which challenger takes which key this run. `keys[k]`: the item on key
    /// k, nullopt when the key is not open to an upsert. `challengers[c]`:
    /// challenger scores. `fits[k][c]`: challenger c may go on key k (missing
    /// entries = no). `margin`: fCombatChallengerMargin (below 0 or not
    /// finite: none).
    ///
    /// For each open key, its best challenger (highest score, ties: lower
    /// index) that fits and is not already placed: it takes the key when the
    /// key is covered, or when it beats the key's item by the margin. Greedy
    /// over the keys' picks: the covered keys first, then (0.24.41) the
    /// higher challenger score, then the wider lead (ties: lower key); one
    /// challenger per key and one key per challenger, at most `maxPicks` in
    /// all (the game passes 1: one upsert per page per run).
    ///
    /// `requiredLead` > 0 (0.24.41: the page is inside its spacing, and
    /// SkipSpacingLead is on): only a pick that leads by at least that much,
    /// never a covered one (it asks no lead, so it waits for the page), and
    ///
    /// Never (0.24.42, inside the spacing or not) a challenger whose answer
    /// (`challengerAnswers[c]`) another key already shows (`keyAnswers`,
    /// AnsweredOnAnotherKey): the key then asks its next fitting challenger,
    /// which may answer something else. Missing entries: no answer. A pick's
    /// answer counts for the picks after it in the same plan.
    ///
    /// `classCap` (0.24.68, UpsertClassCap): both scores are weighed after
    /// the class cap on a Regular key, every lead and order above included; a
    /// pick's class and score count for the picks after it. An item on the
    /// key whose term is -inf (a discount of 0: the page would not show it)
    /// takes any finite challenger, as a covered key does, and like a
    /// covered key it waits out the page's spacing (its lead is +inf).
    [[nodiscard]] inline std::vector<CombatUpsertPick> PlanCombatUpserts(
        const std::vector<std::optional<UpsertKey>>& keys, const std::vector<SlotScore>& challengers,
        const std::vector<std::vector<bool>>& fits, double margin,
        std::size_t maxPicks = std::numeric_limits<std::size_t>::max(), double requiredLead = 0.0,
        const std::vector<int>& keyAnswers = {}, const std::vector<int>& challengerAnswers = {},
        const UpsertClassCap& classCap = {})
    {
        std::vector<CombatUpsertPick> picks;
        if (!(margin >= 0.0) || !std::isfinite(margin)) return picks;   // off
        std::vector<std::size_t> order;
        for (std::size_t c = 0; c < challengers.size(); ++c) {
            if (std::isfinite(challengers[c])) order.push_back(c);
        }
        std::stable_sort(order.begin(), order.end(),
            [&challengers](std::size_t a, std::size_t b) { return challengers[a] > challengers[b]; });
        // The covered keys rank before any lead; among them, the lower key.
        // Then the challenger the ranking wants most (after the cap), then
        // the wider lead.
        auto before = [](const CombatUpsertPick& a, const CombatUpsertPick& b) {
            if (a.covered != b.covered) return a.covered;
            if (a.covered) return false;
            if (a.score != b.score) return a.score > b.score;
            return a.lead > b.lead;
        };
        const bool spaced = requiredLead > 0.0 && std::isfinite(requiredLead);
        std::vector<int> answersNow(keyAnswers);
        if (answersNow.size() < keys.size()) answersNow.resize(keys.size(), kNoAnswer);
        // The class cap's view of the page, moved on by each pick.
        const bool capOn = classCap.Active();
        std::vector<int> classesNow(classCap.keyClasses);
        std::vector<SlotScore> scoresNow(classCap.keyScores);
        if (capOn) {
            if (classesNow.size() < keys.size()) classesNow.resize(keys.size(), -1);
            if (scoresNow.size() < keys.size()) scoresNow.resize(keys.size(), kUnrankedScore);
        }
        const auto classOf = [&classCap](std::size_t c) {
            return c < classCap.challengerClasses.size() ? classCap.challengerClasses[c] : -1;
        };
        std::vector<bool> keyTaken(keys.size(), false);
        std::vector<bool> challengerTaken(challengers.size(), false);
        struct Capped
        {
            std::size_t c;
            SlotScore term;
            SlotScore score;
        };
        std::vector<Capped> asked;
        asked.reserve(order.size());
        while (picks.size() < maxPicks) {
            std::optional<CombatUpsertPick> best;
            for (std::size_t k = 0; k < keys.size(); ++k) {
                if (keyTaken[k] || !keys[k] || k >= fits.size()) continue;
                const auto& key = *keys[k];
                const SlotScore keyTerm = capOn ? UpsertHolderCap(classCap, classesNow, scoresNow, k) : 0.0;
                const SlotScore keyScore = key.score + keyTerm;
                const bool shutOut = !key.covered && std::isfinite(key.score) && keyTerm == kUnrankedScore;
                // This key's fitting challengers in the order of their
                // capped score (the raw order when the cap is off: stable).
                asked.clear();
                for (const std::size_t c : order) {
                    if (challengerTaken[c] || c >= fits[k].size() || !fits[k][c]) continue;
                    const SlotScore term = capOn ? UpsertChallengerCap(classCap, classesNow, k, classOf(c)) : 0.0;
                    asked.push_back({ c, term, challengers[c] + term });
                }
                if (capOn) {
                    std::stable_sort(asked.begin(), asked.end(),
                        [](const Capped& a, const Capped& b) { return a.score > b.score; });
                }
                for (const auto& [c, term, score] : asked) {
                    // A capped score of -inf (a discount of 0) never takes a
                    // key, and every one after it is -inf too.
                    if (!std::isfinite(score)) break;
                    // The best fitting challenger: a lower score cannot clear
                    // a lead the best one missed.
                    if (!key.covered && !shutOut && !CombatUpsertBeats(score, keyScore, margin)) break;
                    const CombatUpsertPick pick{ k, c, score - keyScore, key.covered, score, term, keyTerm };
                    if (spaced && (pick.covered || shutOut || pick.lead < requiredLead)) break;
                    // Its answer is on another key: the next one down may
                    // answer something else and still clear the line.
                    const int answer = c < challengerAnswers.size() ? challengerAnswers[c] : kNoAnswer;
                    if (AnsweredOnAnotherKey(answersNow, k, answer)) continue;
                    if (!best || before(pick, *best)) best = pick;
                    break;
                }
            }
            if (!best) break;
            keyTaken[best->key] = true;
            challengerTaken[best->challenger] = true;
            answersNow[best->key] = best->challenger < challengerAnswers.size()
                ? challengerAnswers[best->challenger] : kNoAnswer;
            if (capOn) {
                classesNow[best->key] = classOf(best->challenger);
                scoresNow[best->key] = challengers[best->challenger];
            }
            picks.push_back(*best);
        }
        return picks;
    }

    /// An item a key that changes in a fight could take instead (0.24.42).
    struct RefillOption
    {
        SlotScore score = kUnrankedScore;
        int answer = kNoAnswer;
    };

    /// The key `key` changes this run to an item whose answer another key
    /// shows: the best option (highest score, ties the lower index; a score
    /// that is not finite never, nor one below `floor`) whose answer no key
    /// but `key` shows; nullopt when none does, and the key keeps the item it
    /// was given. `floor`: the page's weakest ordinary item, so a refill never
    /// shows something the page would not (-inf: no floor).
    [[nodiscard]] inline std::optional<std::size_t> PickOneAnswerRefill(const std::vector<int>& keyAnswers,
        std::size_t key, const std::vector<RefillOption>& options,
        SlotScore floor = -std::numeric_limits<SlotScore>::infinity())
    {
        std::optional<std::size_t> best;
        for (std::size_t i = 0; i < options.size(); ++i) {
            const auto& o = options[i];
            if (!std::isfinite(o.score) || o.score < floor || AnsweredOnAnotherKey(keyAnswers, key, o.answer)) continue;
            if (!best || o.score > options[*best].score) best = i;
        }
        return best;
    }

    /// An item as the upsert compares them: the same form and stack, or the
    /// same display name (as post-lock dedup does).
    struct UpsertItem
    {
        uint32_t formID = 0;
        uint16_t uniqueID = 0;
        std::string name;

        [[nodiscard]] bool Same(uint32_t f, uint16_t u, std::string_view n) const noexcept
        {
            return (formID == f && uniqueID == u) || (!name.empty() && name == n);
        }
    };

    /// Since when each challenger has been wanted without a break
    /// (fCombatWantedSec): on the page the upsert challenges from and on no
    /// key. An item that drops out of the list -- it stopped being wanted, or
    /// a key shows it -- starts over when it comes back, so an item that just
    /// left a key has no wanted time from the runs it was shown. Per fight.
    class CombatWantedClock
    {
    public:
        /// This run's wanted items. Each keeps its start while it stays in
        /// the list; one new to it starts at `nowMs`; the rest are forgotten.
        void Note(const std::vector<UpsertItem>& wanted, double nowMs)
        {
            std::vector<Since> next;
            next.reserve(wanted.size());
            for (const auto& w : wanted) {
                double since = nowMs;
                for (const auto& s : m_since) {
                    if (s.item.Same(w.formID, w.uniqueID, w.name)) {
                        since = s.sinceMs;
                        break;
                    }
                }
                next.push_back({ w, since });
            }
            m_since = std::move(next);
        }

        /// How long the item has been wanted at `nowMs`; < 0 when it is not.
        [[nodiscard]] double ForMs(uint32_t formID, uint16_t uniqueID, std::string_view name,
            double nowMs) const noexcept
        {
            for (const auto& s : m_since) {
                if (s.item.Same(formID, uniqueID, name)) return nowMs - s.sinceMs;
            }
            return -1.0;
        }

        /// `ms` passed that does not count (the game was suspended): every
        /// wait resumes where it stopped.
        void Skip(double ms) noexcept
        {
            if (!(ms > 0.0)) return;
            for (auto& s : m_since) s.sinceMs += ms;
        }

        void Clear() noexcept { m_since.clear(); }

        [[nodiscard]] std::size_t Size() const noexcept { return m_since.size(); }

    private:
        struct Since
        {
            UpsertItem item;
            double sinceMs = 0.0;
        };
        std::vector<Since> m_since;
    };

    /// When a waiting challenger's time gates have all opened (0.24.29, review
    /// of PR #254): the latest of its wanted clock reaching fCombatWantedSec
    /// (`maturesAtMs`), the end of its recent-departure wait
    /// (`excludedUntilMs`), the page's spacing (`pageOpenAtMs`), the hold
    /// after the Wheeler wheel closed (`wheelOpenAtMs`) and the first key
    /// opening on time (`keysOpenAtMs`: CombatUpsertGateWaitMs); -inf for a
    /// gate that is not closed.
    [[nodiscard]] constexpr double UpsertOpenAtMs(double maturesAtMs, double excludedUntilMs, double pageOpenAtMs,
        double wheelOpenAtMs, double keysOpenAtMs) noexcept
    {
        double at = maturesAtMs;
        if (excludedUntilMs > at) at = excludedUntilMs;
        if (pageOpenAtMs > at) at = pageOpenAtMs;
        if (wheelOpenAtMs > at) at = wheelOpenAtMs;
        if (keysOpenAtMs > at) at = keysOpenAtMs;
        return at;
    }

    /// When the pipeline must next run for the combat upsert: the earliest of
    /// the challengers' opening times (UpsertOpenAtMs) after `nowMs`; +inf
    /// when none is still ahead. The wanted clock moves only on a run, and a
    /// quiet fight skips runs (nothing hashed changes once its element is
    /// held), so without this a matured wait sat until an unrelated change.
    /// A challenger whose gates are already open schedules nothing: it was
    /// judged on this run, and only a change the hash sees changes that.
    [[nodiscard]] inline double NextUpsertWakeMs(const std::vector<double>& openAtMs, double nowMs) noexcept
    {
        double wake = std::numeric_limits<double>::infinity();
        for (const double at : openAtMs) {
            if (at > nowMs && at < wake) wake = at;
        }
        return wake;
    }

    /// What the upsert must remember between runs, page-wide: the items that
    /// recently left a key, and when the page last took an upsert. Times are
    /// ms on one monotonic clock.
    ///
    /// 0.24.29 (review of PR #254): every departure is alike, an upsert's too.
    /// The item an upsert displaced used to be barred for the rest of the
    /// fight; under one fixed margin and the wanted clock it may come back
    /// once it is off its key for `recentMs` and beats the key's item by the
    /// margin (the fight changed, not a flicker). The flag that barred it was
    /// set by SlotLocker's churn pass on every upsert, overriding the upsert
    /// path's own note, so a Resist Fire bumped off a covered key never came
    /// back; it is gone, and no path can bar an item for the fight.
    class CombatUpsertMemory
    {
    public:
        /// `item` stopped showing on a key at `nowMs`, for whatever reason.
        void NoteLeft(UpsertItem item, double nowMs)
        {
            for (auto& d : m_left) {
                if (d.item.Same(item.formID, item.uniqueID, item.name)) {
                    d.atMs = nowMs;
                    return;
                }
            }
            m_left.push_back({ std::move(item), nowMs });
        }

        /// Not a challenger: left a key less than `recentMs` ago.
        [[nodiscard]] bool Excluded(uint32_t formID, uint16_t uniqueID, std::string_view name, double nowMs,
            double recentMs) const noexcept
        {
            for (const auto& d : m_left) {
                if (!d.item.Same(formID, uniqueID, name)) continue;
                if (nowMs - d.atMs < recentMs) return true;
            }
            return false;
        }

        /// When the item's recent-departure wait ends (it left a key at most
        /// `recentMs` before); -inf when it has not left one.
        [[nodiscard]] double ExcludedUntilMs(uint32_t formID, uint16_t uniqueID, std::string_view name,
            double recentMs) const noexcept
        {
            double until = -std::numeric_limits<double>::infinity();
            for (const auto& d : m_left) {
                if (d.item.Same(formID, uniqueID, name) && d.atMs + recentMs > until) until = d.atMs + recentMs;
            }
            return until;
        }

        /// The page may take an upsert: none yet, or the last one at least
        /// `spacingMs` ago.
        [[nodiscard]] bool PageOpen(double nowMs, double spacingMs) const noexcept
        {
            return !m_hasUpsert || nowMs - m_lastUpsertMs >= spacingMs;
        }

        /// When the page may take its next upsert; -inf when it has taken none.
        [[nodiscard]] double PageOpenAtMs(double spacingMs) const noexcept
        {
            return m_hasUpsert ? m_lastUpsertMs + spacingMs : -std::numeric_limits<double>::infinity();
        }

        void NoteUpsert(double nowMs) noexcept
        {
            m_hasUpsert = true;
            m_lastUpsertMs = nowMs;
        }

        /// Drop departures older than `recentMs`.
        void Prune(double nowMs, double recentMs)
        {
            std::erase_if(m_left, [&](const Left& d) { return nowMs - d.atMs >= recentMs; });
        }

        /// Combat over: the next fight's first upsert need not wait out the
        /// page spacing. Recent departures stay until they age out.
        void EndFight() noexcept { m_hasUpsert = false; }

        void Clear()
        {
            m_left.clear();
            m_hasUpsert = false;
        }

        [[nodiscard]] std::size_t Size() const noexcept { return m_left.size(); }

    private:
        struct Left
        {
            UpsertItem item;
            double atMs = 0.0;
        };
        std::vector<Left> m_left;
        bool m_hasUpsert = false;
        double m_lastUpsertMs = 0.0;
    };
}
