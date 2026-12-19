#pragma once

// =============================================================================
// FILTER REASON (0.23.46) -- why CandidateFilters dropped a gathered candidate
// =============================================================================
// The old engine's hard filters (candidate/CandidateFilters) drop a gathered
// candidate before scoring: unaffordable, already equipped, a full vital, its
// buff already active, on cooldown, a duplicate, past the size limit. The
// selection log v3 marks such an item `held` without `eligible`, and until
// 0.23.46 nothing said which filter it was ("buff already active" looked the
// same as unaffordable or equipped). Doc 11 (section 2.3, step 3) asks for the
// reason on the row, `filtered_by`, so the shadow fit can tell the active-buff
// filters' drops (a covered item) from the rest.
//
// LOGGING ONLY at first (0.23.46): the filters decided exactly as before; this
// named the branch that decided. The names are written into every v3 head
// ("filters"), and a row's `fb` column indexes that list. R8.1 (0.23.55)
// appended the four hard gates, which do decide: they are the old engine's
// context zeros and the favourites Suppress skip, moved out of the scorer.
//
// Pure: standard library only (src/core/README.md).
// =============================================================================

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace Huginn::Core::Filter
{
    /// The filter that dropped a candidate, in the filters' own order.
    enum class Reason : std::uint8_t
    {
        affordability,    // a spell over the magicka on hand (uncastable policy Disallow), or a count of 0
        equipped,         // already in a hand / nocked / worn
        full_health,      // a heal on full health
        full_magicka,     // a magicka restore on full magicka
        full_stamina,     // a stamina restore on full stamina
        // --- the active-buff filters (doc 11's "covered" items) ---
        invisibility,     // invisibility already on
        muffle,           // muffle already on
        armor,            // an armour spell while any armour-rating buff is up
        summon_limit,     // a summon spell with the player's summon limit reached
        warming,          // a warming aura already running
        waterbreathing,   // water breathing already on
        resist,           // a resist whose element the player already resists past the threshold
        // --- after the visitor ---
        cooldown,         // used a moment ago
        duplicate,        // a second candidate with the same key (the first one stays eligible)
        truncated,        // past maxCandidatesAfterFilter
        // --- the hard gates (R8.1, 0.23.55; core/HardGates.h): the old engine's
        // context zeros, run in the visitor before the active-buff filters.
        // Appended, so the ranges above keep their values and old files read
        // the same (a row's fb indexes its own head's list).
        no_follower,          // a spell or scroll for someone else, no follower near
        no_workstation,       // fortify apparel, no station up for any craft it fortifies
        not_dark,             // a torch while darkness does not apply
        favorite_suppressed,  // a favourite under [Favorites] sFavoritesMode = Suppress
        // 0.24.29 (core/LockReach.h), appended like the gates above
        lock_out_of_reach,    // an unlock spell, scroll or staff that cannot open the lock in the crosshair
        resist_weaker,        // a resist potion weaker than another of its element on hand (core/ResistPotions.h)
        // 0.24.31 (core/HardGates.h NotAtAlly), appended
        no_ally_aimed,        // a spell or scroll for someone else, no ally in the crosshair
        // 0.24.43 (core/LockReach.h OverreachingAmong), appended
        unlock_overreach,     // an unlock item reaching past the least of its kind that opens the lock in the crosshair
        // 0.24.64 (core/HardGates.h GateGear), appended
        skill_not_in_hand,    // skill gear or a put-back that what is in hand rules out (no skill it
                              // fortifies; a skill of the gear over it; the shield's hand busy)
        // 0.24.71 (core/WeaponCoat.h), appended
        weapon_poisoned,      // a poison while the weapon it would go on carries another (the coat's own stays)
        _Count
    };
    inline constexpr std::size_t kReasonCount = static_cast<std::size_t>(Reason::_Count);

    inline constexpr std::array<std::string_view, kReasonCount> kReasonNames{
        "affordability", "equipped",     "full_health", "full_magicka",   "full_stamina",
        "invisibility",  "muffle",       "armor",       "summon_limit",   "warming",
        "waterbreathing", "resist",      "cooldown",    "duplicate",      "truncated",
        "no_follower",    "no_workstation", "not_dark", "favorite_suppressed",
        "lock_out_of_reach", "resist_weaker", "no_ally_aimed", "unlock_overreach",
        "skill_not_in_hand", "weapon_poisoned",
    };

    [[nodiscard]] constexpr std::string_view ReasonName(Reason r) noexcept
    {
        const auto i = static_cast<std::size_t>(r);
        return i < kReasonCount ? kReasonNames[i] : std::string_view("?");
    }

    /// An active-buff filter (doc 11's "covered" items): the need the item
    /// answers is already met -- its buff, or one like it, is running.
    [[nodiscard]] constexpr bool IsActiveBuff(Reason r) noexcept
    {
        return r >= Reason::invisibility && r <= Reason::resist;
    }

    /// A combat-locked key whose item was dropped for this reason takes any
    /// challenger past the wanted clock (core/CombatUpsert.h): the need it
    /// answers is gone (an active-buff filter: its buff is running), or the one
    /// it was cast for is (no_ally_aimed, 0.24.31: no ally in the crosshair --
    /// Fire Shell on Target held a key 17 s after the player looked away from
    /// the follower, Fire Shell on Self off the page, 2026-11-14), or no ally
    /// is near at all (no_follower: the follower died or fell behind), or the
    /// weapon it is for was put away, or the one that took a put-back off
    /// drawn again (skill_not_in_hand), or a poison now that the weapon
    /// carries another (weapon_poisoned, 0.24.71: five poisons took keys in the
    /// 30 s after an Oil of Frost went on, 2026-12-16).
    [[nodiscard]] constexpr bool FreesCombatKey(Reason r) noexcept
    {
        return IsActiveBuff(r) || r == Reason::no_ally_aimed || r == Reason::no_follower ||
               r == Reason::skill_not_in_hand || r == Reason::weapon_poisoned;
    }

    /// One gathered candidate the filters dropped, and why.
    struct Dropped
    {
        std::uint32_t form = 0;
        std::uint16_t uid = 0;   // the stack's unique ID (weapons, armour), else 0
        Reason reason = Reason::affordability;
    };

    /// The reason the filters gave for (form, uid): an exact match first, then
    /// a match on the form where either side has no unique ID (a held row read
    /// without extra data, a candidate of a plain stack). nullopt: the item was
    /// not dropped by a filter in that run (it was eligible, or never gathered).
    [[nodiscard]] inline std::optional<Reason> Find(const std::vector<Dropped>& dropped, std::uint32_t form,
                                                    std::uint16_t uid) noexcept
    {
        const Dropped* loose = nullptr;
        for (const auto& d : dropped) {
            if (d.form != form) continue;
            if (d.uid == uid) return d.reason;
            if (!loose && (d.uid == 0 || uid == 0)) loose = &d;
        }
        if (loose) return loose->reason;
        return std::nullopt;
    }
}
