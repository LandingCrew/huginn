#pragma once

// =============================================================================
// LOCK REACH (0.24.29) -- can this unlock item open the lock in the crosshair?
// =============================================================================
// The lock in the crosshair has a level the activate prompt shows (Novice ..
// Master, or "Requires Key"), so the player knows it (needs.csv,
// lock_in_crosshair). An unlock spell or scroll opens locks up to a level of
// its own. Until 0.24.29 nothing compared the two: the catalog gave every
// Open Lock spell the same utility_unlock value (LoreRim's are scripted, their
// magnitude 0), and lock_in_crosshair is a 0/1 need, so Open Novice Lock was
// offered at an Expert chest (the user, 2026-11-09).
//
// The item's reach is read once, when the catalog maps it, from the text of
// its kept unlock rows: the effect's name and description. Requiem / LoreRim
// say "Open Apprentice Lock" and "opening locks up to apprentice level"; the
// Gray Cowl's Unlock Container "(novice and apprentice)"; Fenrik's Welcome
// "locks with level Expert and below". The highest level word named is the
// reach. A row that names no level (Detonate Lock: "a level 25 points or more
// below your Alteration skill") has an unknown reach, and an item with any
// unknown unlock row is never dropped for its level.
//
// The filter (CandidateFilters, Core::Filter::Reason::lock_out_of_reach):
// with a lock in the crosshair, an unlock item whose reach is below its level
// is dropped; a lock that requires a key drops every unlock item (no spell
// opens it). With no lock in the crosshair nothing is dropped: the score
// decides (lock_in_crosshair x utility_unlock is 0 then).
//
// The least that opens it (0.24.43, Core::Filter::Reason::unlock_overreach):
// of the unlock items of one kind (spells, scrolls, staffs) that open the lock
// in the crosshair, only those of the lowest reach are kept. Every one that
// opens it scored alike on utility_unlock, and the spell terms' positive
// magicka_cost weight and the learned bias of the one pressed last ranked the
// dearest first: Open Expert Lock (400 magicka) at a Novice chest beside Open
// Novice Lock (100). A spell does not stand in for a scroll or a staff (each
// spends something else). An item of unknown reach is never dropped, nor does
// it set the lowest. The one in hand counts (the caller adds it though the
// equipped filter dropped it): with Open Novice Lock equipped at a Novice lock,
// Open Apprentice Lock is not offered in its place. A staff that cannot cast
// once more does not count (0.24.45, StaffCanCast): an empty Novice staff
// dropped a charged Adept one at a Novice lock, leaving only the useless one.
//
// Pure: standard library only (src/core/README.md).
// =============================================================================

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace Huginn::Core::Lock
{
    /// The lock levels, as state/StateConstants.h LockLevel numbers them
    /// (the game's lock levels kVeryEasy .. kVeryHard, then kRequiresKey).
    inline constexpr int kNovice = 0;
    inline constexpr int kApprentice = 1;
    inline constexpr int kAdept = 2;
    inline constexpr int kExpert = 3;
    inline constexpr int kMaster = 4;
    inline constexpr int kRequiresKey = 5;

    /// No lock in the crosshair (Gate::Inputs::lockLevel).
    inline constexpr int kNoLock = -1;
    /// An unlock item whose reach no text names; also "not an unlock item".
    inline constexpr int kUnknownReach = -1;

    /// The highest lock level a text names ("novice" .. "master", any case,
    /// as a whole word), or kUnknownReach for none.
    [[nodiscard]] inline int ReachFromText(std::string_view text)
    {
        static constexpr std::array<std::string_view, 5> kWords{ "novice", "apprentice", "adept", "expert", "master" };
        std::string low(text);
        std::ranges::transform(low, low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const auto letter = [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; };
        int best = kUnknownReach;
        for (int level = 0; level < static_cast<int>(kWords.size()); ++level) {
            const auto w = kWords[static_cast<std::size_t>(level)];
            for (auto at = low.find(w); at != std::string::npos; at = low.find(w, at + 1)) {
                const bool startOk = at == 0 || !letter(low[at - 1]);
                const bool endOk = at + w.size() >= low.size() || !letter(low[at + w.size()]);
                if (startOk && endOk) {
                    best = std::max(best, level);
                    break;
                }
            }
        }
        return best;
    }

    /// One unlock row's reach: its description first (it says what the spell
    /// opens), then its name.
    [[nodiscard]] inline int RowReach(std::string_view name, std::string_view description)
    {
        const int d = ReachFromText(description);
        return d != kUnknownReach ? d : ReachFromText(name);
    }

    /// Folds one unlock row's reach into an item's (start from `first = true`):
    /// the highest of its rows, and unknown as soon as one row is unknown.
    struct ItemReach
    {
        int reach = kUnknownReach;
        bool any = false;      // the item keeps an unlock row
        bool unknown = false;  // one of them names no level

        void Add(int rowReach) noexcept
        {
            any = true;
            if (rowReach == kUnknownReach) unknown = true;
            else reach = std::max(reach, rowReach);
        }
        [[nodiscard]] int Value() const noexcept { return (!any || unknown) ? kUnknownReach : reach; }
    };

    /// The lock the crosshair shows: its level, kNoLock when the crosshair is
    /// on no lock. The one reading of WorldState's pair (the hard gate, the
    /// skip gate's compare, lock_in_crosshair).
    [[nodiscard]] constexpr int CrosshairLock(bool lookingAtLock, int level) noexcept
    {
        return lookingAtLock ? level : kNoLock;
    }

    /// lock_in_crosshair (needs.csv): a lock a spell, scroll or lockpick can
    /// open -- any but none and one that requires a key.
    [[nodiscard]] constexpr bool Pickable(int lock) noexcept
    {
        return lock != kNoLock && lock < kRequiresKey;
    }

    /// 0.24.43: how long the unlock filters keep a lock after the crosshair
    /// leaves it.
    inline constexpr double kLockHoldSec = 5.0;

    /// The lock the unlock filters read (lock_out_of_reach, unlock_overreach):
    /// the crosshair's, or the last pickable one for kLockHoldSec after the
    /// crosshair left it. Without it a glance away let every unlock spell
    /// back, the dearest took the key, and the next look at the lock dropped
    /// it again: key 3 went Open Apprentice Lock -> Open Expert Lock -> Open
    /// Apprentice Lock -> Open Expert Lock in 13 s (2026-11-30 22:12:45 to
    /// 22:12:58). Another lock in the crosshair takes over at once; one that
    /// needs a key is shown as it is and forgets the held one. The need
    /// (lock_in_crosshair) is not held: it reads the crosshair.
    class LockHold
    {
    public:
        [[nodiscard]] int Update(int crosshairLock, double nowSec) noexcept
        {
            if (Pickable(crosshairLock)) {
                m_level = crosshairLock;
                m_seenSec = nowSec;
                return crosshairLock;
            }
            if (crosshairLock != kNoLock) {
                m_level = kNoLock;
                return crosshairLock;
            }
            if (m_level != kNoLock && nowSec - m_seenSec <= kLockHoldSec) return m_level;
            m_level = kNoLock;
            return kNoLock;
        }

    private:
        int m_level = kNoLock;
        double m_seenSec = 0.0;
    };

    /// One unlock item for unlock_overreach: its kind (any number the caller
    /// keeps apart: spell, scroll, staff) and its reach.
    struct UnlockItem
    {
        int kind = 0;
        int reach = kUnknownReach;
    };

    /// unlock_overreach (0.24.43): which of `items` reach past the lowest
    /// reach, among the items of their kind that open `lockLevel` (a known
    /// reach at or above it). None with no pickable lock in the crosshair, and
    /// never an item of unknown reach. `items` may hold entries that only set
    /// the lowest (an unlock spell in hand, dropped as equipped): the caller
    /// reads only its own entries' answers.
    [[nodiscard]] inline std::vector<bool> OverreachingAmong(const std::vector<UnlockItem>& items, int lockLevel)
    {
        std::vector<bool> out(items.size(), false);
        if (!Pickable(lockLevel)) return out;
        const auto opens = [lockLevel](const UnlockItem& u) { return u.reach != kUnknownReach && u.reach >= lockLevel; };
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (!opens(items[i])) continue;
            for (const auto& other : items) {
                if (other.kind == items[i].kind && opens(other) && other.reach < items[i].reach) {
                    out[i] = true;
                    break;
                }
            }
        }
        return out;
    }

    /// 0.24.45: whether a staff has the charge for one more cast, for the
    /// least-reach pick (a staff that cannot is not an UnlockItem: it neither
    /// sets the lowest nor is dropped for it). `chargeFraction` is the charge
    /// left over the capacity (0-1), `capacity` the charge it holds full,
    /// `costPerUse` one cast's charge: its enchantment's base cost. A perk that
    /// cuts the cost is not read, so a staff with exactly a cheapened cast left
    /// reads empty; it is then only left out of the comparison, never dropped.
    /// The weapon registry reads a capacity of 1 before it reads the stack
    /// (WeaponClassifier's placeholder, full), and real capacities run to
    /// hundreds: a capacity of 1 or less, or an unknown cost (0 or less),
    /// counts as unknown, and then only a staff with no charge at all is empty.
    [[nodiscard]] constexpr bool StaffCanCast(float chargeFraction, float capacity, float costPerUse) noexcept
    {
        if (!(chargeFraction > 0.0f)) return false;
        if (!(capacity > 1.0f) || !(costPerUse > 0.0f)) return true;
        // the fraction is charge / capacity; a hair of slack for its rounding
        return chargeFraction * capacity >= costPerUse * (1.0f - 1e-4f);
    }

    /// lock_out_of_reach: an unlock item that cannot open the lock in the
    /// crosshair. `lockLevel` is kNoLock without one (CrosshairLock).
    [[nodiscard]] constexpr bool OutOfReach(bool unlocks, int reach, int lockLevel) noexcept
    {
        if (!unlocks || lockLevel == kNoLock) return false;
        if (lockLevel >= kRequiresKey) return true;
        return reach != kUnknownReach && reach < lockLevel;
    }
}
