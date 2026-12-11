#pragma once

// =============================================================================
// SKILL GEAR (0.24.64) -- armour that fortifies a skill the player can hold
// =============================================================================
// A circlet of archery is worth wearing while a bow is in hand. This is which
// effect columns name such a skill, which skills are in hand (the need
// vector's own loadout readings), and whether a piece beats what it would take
// off. What it took off is offered back by core/GearPutBack.h.
//
// loadout_staff and loadout_quarterstaff match nothing: a staff casts at its
// record's numbers, and the quarterstaff is the mage's walking stick.
//
// Pure: standard library only (src/core/README.md).
// =============================================================================

#include "core/EffectColumns.h"
#include "core/NeedIds.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace Huginn::Core::SkillGear
{
    /// One held skill: the loadout need that is on while it is in hand, and the
    /// effect column that fortifies it.
    struct HandSkill
    {
        Needs::NeedId need;
        Effect::Col col;
    };

    inline constexpr std::array<HandSkill, 9> kHandSkills{ {
        { Needs::NeedId::loadout_archery, Effect::Col::fortify_skill_archery },
        { Needs::NeedId::loadout_one_handed, Effect::Col::fortify_skill_one_handed },
        { Needs::NeedId::loadout_two_handed, Effect::Col::fortify_skill_two_handed },
        { Needs::NeedId::loadout_shield, Effect::Col::fortify_skill_block },
        { Needs::NeedId::loadout_destruction, Effect::Col::fortify_skill_destruction },
        { Needs::NeedId::loadout_conjuration, Effect::Col::fortify_skill_conjuration },
        { Needs::NeedId::loadout_restoration, Effect::Col::fortify_skill_restoration },
        { Needs::NeedId::loadout_alteration, Effect::Col::fortify_skill_alteration },
        { Needs::NeedId::loadout_illusion, Effect::Col::fortify_skill_illusion },
    } };

    /// A loadout need is a step (0 / 1): on at >= 0.5.
    inline constexpr float kInHand = 0.5f;

    /// One bit per entry of kHandSkills.
    using Mask = std::uint16_t;

    /// The skills in hand, off the need vector's values.
    [[nodiscard]] constexpr Mask InHand(const std::array<float, Needs::kNeedCount>& need) noexcept
    {
        Mask m = 0;
        for (std::size_t i = 0; i < kHandSkills.size(); ++i) {
            if (need[static_cast<std::size_t>(kHandSkills[i].need)] >= kInHand) m |= static_cast<Mask>(1u << i);
        }
        return m;
    }

    /// The skills in hand, counted for kIdleMs after they leave it: a weapon
    /// swap passes through empty hands. The one reading both sides use -- the
    /// gate that offers skill gear and the put-back -- so exactly one holds.
    inline constexpr std::int64_t kIdleMs = 2000;

    class HeldSkills
    {
    public:
        /// Every tick. @return the skills held.
        Mask Update(Mask inHand, std::int64_t nowMs) noexcept
        {
            for (std::size_t i = 0; i < lastMs_.size(); ++i) {
                const auto bit = static_cast<Mask>(1u << i);
                if (inHand & bit) {
                    lastMs_[i] = nowMs;
                    held_ |= bit;
                }
                else if (nowMs - lastMs_[i] >= kIdleMs) {
                    held_ &= static_cast<Mask>(~bit);
                }
            }
            return held_;
        }
        [[nodiscard]] Mask Held() const noexcept { return held_; }

    private:
        std::array<std::int64_t, kHandSkills.size()> lastMs_{};
        Mask held_ = 0;
    };

    /// What a piece adds to each held skill (the enchantment's magnitudes).
    struct Values
    {
        std::array<float, kHandSkills.size()> v{};

        /// One effect: ignored unless its column is a held skill's.
        constexpr void Add(Effect::Col col, float magnitude) noexcept
        {
            if (!(magnitude > 0.0f)) return;
            for (std::size_t i = 0; i < kHandSkills.size(); ++i) {
                if (kHandSkills[i].col == col) v[i] += magnitude;
            }
        }

        [[nodiscard]] constexpr Mask Skills() const noexcept
        {
            Mask m = 0;
            for (std::size_t i = 0; i < v.size(); ++i) {
                if (v[i] > 0.0f) m |= static_cast<Mask>(1u << i);
            }
            return m;
        }

        /// What the piece is worth with these skills in hand.
        [[nodiscard]] constexpr float Over(Mask inHand) const noexcept
        {
            float sum = 0.0f;
            for (std::size_t i = 0; i < v.size(); ++i) {
                if ((inHand >> i) & 1u) sum += v[i];
            }
            return sum;
        }
    };

    /// Two pieces that cannot be worn together: their biped slots overlap.
    [[nodiscard]] constexpr bool Conflict(std::uint32_t slotsA, std::uint32_t slotsB) noexcept
    {
        return (slotsA & slotsB) != 0;
    }

    /// Biped slot 39.
    inline constexpr std::uint32_t kShieldSlot = 1u << 9;

    /// Would this piece take what the left hand holds? A shield does: a weapon,
    /// spell or torch, or a bow or two-hander. `leftHandBusy`: it holds one of
    /// those (not another shield, which is worn armour: Conflict).
    [[nodiscard]] constexpr bool TakesLeftHand(std::uint32_t slots, bool leftHandBusy) noexcept
    {
        return leftHandBusy && (slots & kShieldSlot) != 0;
    }

    /// Worth putting on: more, over the skills in hand, than the worn pieces it
    /// would take off (`wornValue`, their sum; plain armour counts 0).
    [[nodiscard]] constexpr bool BeatsWorn(const Values& piece, Mask inHand, float wornValue) noexcept
    {
        return piece.Over(inHand) > wornValue;
    }
}
