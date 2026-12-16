#pragma once

// =============================================================================
// CROSS FEATURES -- the runtime columns of cap(i)
// =============================================================================
// These effects.csv columns depend on the item AND the player's state right
// now, so they cannot sit in the static catalog (implementation map, Phase 1):
//
//   overshoot_health/_magicka/_stamina  how far a restore overshoots the gap
//   weapon_charge                        an enchanted weapon's charge left
//   stack_count                          how many the player carries
//   ammo_matches_launcher                arrows with a bow, bolts with a crossbow
//   school_fortified                     the spell's school has an active Fortify
//   skill_matches_hand                   a fortify-skill potion or food for what
//                                        is in hand (0.24.65)
//
// The game side (src/effect/CrossFeatures.*) reads the state and calls these.
// Since R8.3 (0.24.0) they are attributes a_j of the choice score (mu), through
// PipelineCoordinator::AttrOf; `hg cap` shows them.
//
// Pure: standard library only (src/core/README.md).
// =============================================================================

#include "core/EffectMapper.h"
#include "core/NeedIds.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace Huginn::Core::Effect
{
    /// clamp((restored - gap) / max, -1, 1). `restored` is the item's total
    /// (magnitude x max(duration, 1)); a full-restore sentinel restores `max`.
    /// The gap is the deficit now plus what is lost while the restore runs
    /// (0.24.34): `lossPerSec` x `durationSec`, capped at `max` -- a heal over
    /// 20 s mid-fight meets the damage still coming, so its total is not an
    /// overshoot of today's gap (Restore Health (Remarkable), 240 over 20 s,
    /// read +0.64 at 59% missing, 2026-11-18). Instant restores (0 s) and no
    /// loss read the gap as before. 0 when the vital's maximum is unknown.
    [[nodiscard]] inline float Overshoot(float restored, bool fullRestore, float deficit, float maxValue,
                                         float durationSec = 0.0f, float lossPerSec = 0.0f) noexcept
    {
        if (!(maxValue > 0.0f)) return 0.0f;
        const float amount = fullRestore ? maxValue : std::max(restored, 0.0f);
        const float coming = std::max(lossPerSec, 0.0f) * std::max(durationSec, 0.0f);
        const float d = std::clamp(std::max(deficit, 0.0f) + coming, 0.0f, maxValue);
        return std::clamp((amount - d) / maxValue, -1.0f, 1.0f);
    }

    /// Current / max charge, in [0, 1]; 0 for an unenchanted item (max <= 0).
    [[nodiscard]] inline float WeaponCharge(float current, float maxCharge) noexcept
    {
        if (!(maxCharge > 0.0f)) return 0.0f;
        return std::clamp(current / maxCharge, 0.0f, 1.0f);
    }

    /// log1p(count) / log1p(20), saturating at 1 (20 or more carried).
    [[nodiscard]] inline float StackCount(std::int32_t count) noexcept
    {
        if (count <= 0) return 0.0f;
        return std::min(1.0f, static_cast<float>(std::log1p(static_cast<double>(count)) / std::log1p(20.0)));
    }

    enum class Launcher : std::uint8_t { None, Bow, Crossbow };

    /// 1 when the ammo fits the launcher in hand: arrows with a bow, bolts with
    /// a crossbow.
    [[nodiscard]] inline float AmmoMatchesLauncher(bool isBolt, Launcher inHand) noexcept
    {
        if (inHand == Launcher::Bow) return isBolt ? 0.0f : 1.0f;
        if (inHand == Launcher::Crossbow) return isBolt ? 1.0f : 0.0f;
        return 0.0f;
    }

    /// Bit per school (core/EffectMapper.h School: Alteration = 1 ...
    /// Restoration = 5) of the Fortify <school> effects active on the player.
    using SchoolMask = std::uint8_t;

    [[nodiscard]] constexpr SchoolMask SchoolBit(std::uint8_t school) noexcept
    {
        return school == 0 || school > 7 ? SchoolMask{ 0 } : static_cast<SchoolMask>(1u << school);
    }

    /// 1 when the item's school has an active Fortify <school> on the player.
    [[nodiscard]] inline float SchoolFortified(std::uint8_t itemSchool, SchoolMask fortified) noexcept
    {
        return (SchoolBit(itemSchool) & fortified) != 0 ? 1.0f : 0.0f;
    }

    // --- skill_matches_hand (0.24.65) -----------------------------------------
    // The soak's fortify-skill potions (2026-12-06): the family x situation
    // weights (combat_onset / boss_fight x fortify_skill, in_combat x
    // fortify_combat) lift every potion of the family alike, so with a
    // Destruction spell in hand Fortify Marksman ranked with Fortify
    // Destruction. This column says "this item's skill is what is in hand";
    // its weights by situation are learned (no obvious pair: prior 0).
    //
    // The definition is the offline fit's (tools/fit/synth.py skill_matches_hand,
    // HAND_SKILL, HAND_ON, SKILL_MATCH_KINDS) and reads the same inputs it
    // does: the need vector's loadout needs (as the selection log writes them)
    // and the item's cap. 1 when the cap carries a fortify column > 0 that a
    // hand need on (>= 0.5) matches, max over both hands (two needs on: either
    // column matches); else 0. Only a Potion or Food row carries it (what the
    // player drinks or eats). loadout_staff and loadout_quarterstaff match
    // nothing (a staff casts at its record's numbers; the quarterstaff is the
    // mage's walking stick), nor does a family column alone (fortify_skill).

    struct HandSkill
    {
        Needs::NeedId need;
        Col col;
    };

    /// synth.py HAND_SKILL, in its order.
    inline constexpr std::array<HandSkill, 10> kHandSkill{ {
        { Needs::NeedId::loadout_destruction, Col::fortify_skill_destruction },
        { Needs::NeedId::loadout_conjuration, Col::fortify_skill_conjuration },
        { Needs::NeedId::loadout_restoration, Col::fortify_skill_restoration },
        { Needs::NeedId::loadout_alteration, Col::fortify_skill_alteration },
        { Needs::NeedId::loadout_illusion, Col::fortify_skill_illusion },
        { Needs::NeedId::loadout_archery, Col::fortify_skill_archery },
        { Needs::NeedId::loadout_one_handed, Col::fortify_skill_one_handed },
        { Needs::NeedId::loadout_two_handed, Col::fortify_skill_two_handed },
        { Needs::NeedId::loadout_shield, Col::fortify_skill_block },
        { Needs::NeedId::hands_empty, Col::fortify_combat_unarmed },
    } };

    /// synth.py HAND_ON: a loadout need is a step (0 / 1), on at >= 0.5.
    inline constexpr float kHandOn = 0.5f;

    /// synth.py SKILL_MATCH_KINDS.
    [[nodiscard]] constexpr bool SkillMatchKind(Kind k) noexcept { return k == Kind::Potion || k == Kind::Food; }

    /// 1 when `cap` carries a fortify column a hand need on in `need`
    /// matches (synth.py skill_matches_hand); the kind is not checked here.
    /// 0.24.66: never a narcotic (synth.py NO_MATCH_COLS). LoreRim's Skoomas
    /// fortify one-handed, two-handed and unarmed for 3 minutes and damage
    /// maximum magicka and stamina by 100 for 30; matched, a Skooma ranked
    /// second at a wolf fight's onset with a sword in hand (2026-12-16).
    [[nodiscard]] inline float SkillMatchesHand(const Cap& cap,
                                                const std::array<float, Needs::kNeedCount>& need) noexcept
    {
        if (Get(cap, Col::narcotic) > 0.0f) return 0.0f;
        for (const auto& [n, c] : kHandSkill) {
            if (need[static_cast<std::size_t>(n)] >= kHandOn && Get(cap, c) > 0.0f) return 1.0f;
        }
        return 0.0f;
    }

    /// The same for an item of `kind`: 0 unless a Potion or Food.
    [[nodiscard]] inline float SkillMatchesHand(Kind kind, const Cap& cap,
                                                const std::array<float, Needs::kNeedCount>& need) noexcept
    {
        return SkillMatchKind(kind) ? SkillMatchesHand(cap, need) : 0.0f;
    }
}
