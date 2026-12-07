#pragma once

// =============================================================================
// EFFECT REPEAT DISCOUNT (0.24.61) -- the best of each effect before seconds
// =============================================================================
// The top of the ranking is nearly tied (rank 8 to 9: median gap 0.065 in mu
// against an sd of about 1.6), and by ranking alone the top 8 held three or
// more items of one kind and effect in 53% of contexts -- mostly three to five
// frost or fire spells -- and the shown page, after the class cap and the
// hold, in 22% (the mage's logs, 2026-10-31..12-06, 14,427 contexts;
// analysis/2026-12-06/bunching/bunching-review.md). Near-duplicate options take
// share mostly from each other (nested logit, "red bus / blue bus"), so a
// third frost spell is worth little on a page.
//
// The user's rule (2026-12-06): "get the highest per effect". On a Regular key
// the highest-scoring item of each (kind, dominant effect) keeps its full
// score; each further item of that kind and effect competes at + ln d, + 2 ln d,
// ... (`[SlotLocker] fEffectRepeatDiscount` = d on exp(score), the class cap's
// arithmetic: ClassCapTerm) once `iEffectFreeSlots` of them rank above it on
// the page. The allocation (core/SlotAllocCore.h) applies it; this file says
// which items share an effect.
//
// The CLUSTER KEY of an item, from cap(i) (the effect catalog's columns,
// core/EffectColumns.h) and its catalog kind:
//
//   1. Gear is clustered by what it is, not by its enchantment: a weapon by its
//      first weapon_type_* column (a fire sword and a frost sword are two
//      swords), ammo by ammo_arrow / ammo_bolt, armour by its first
//      armour_slot_* column. A staff has no weapon_type_* column and falls to 2.
//   2. Everything else (and gear without such a column): its DOMINANT EFFECT,
//      the specific-level column (effects.csv level "specific") with the
//      largest value in cap(i); a tie goes to the column first in effects.csv
//      order. The self_harm family is skipped: it is what a consumable costs
//      its user (Skooma's damage), not what it is for.
//   3. An item with neither (a soul gem, a torch, an effect-less item the
//      catalog knows) is clustered by its kind alone.
//
// The key is (kind, that column, cast at someone else): a spell, a scroll, a
// staff (kind Weapon), a potion, a poison and a food are different kinds, so
// Ice Spike and a Scroll of Ice Spike are not repeats of each other. "Cast at
// someone else" is the TargetsOthers facet (core/CapFacets.h), as the combat
// upsert's one-answer rule reads it (core/CombatUpsert.h AnswerAtOthers): Fire
// Shell on Target is not a repeat of Fire Shell on Self.
//
// EXEMPT (key 0: never discounted, never counted):
//   - summons -- a dominant effect in the summon family (creatures,
//     reanimation, bound weapons). TODO(effect-repeat): the user pinned
//     summons for later (2026-12-06); decide whether a page should hold one
//     summon per creature kind, or treat them as one cluster, then drop this
//     exemption.
//   - an item the catalog has no entry for (no cap(i) to read).
//
// Pure: standard library only (src/core/README.md). Host-tested in
// tests/core/EffectRepeatTests.cpp.
// =============================================================================

#include "core/CapFacets.h"
#include "core/EffectColumns.h"
#include "core/EffectMapper.h"
#include "core/EffectRecords.h"
#include "core/SlotScoreMath.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace Huginn::Core::EffectRepeat
{
    /// The key of an item that is never discounted nor counted.
    inline constexpr std::uint32_t kExempt = 0;

    /// The default settings (`[SlotLocker]`; configs/Huginn.ini says why).
    inline constexpr bool kDefaultOn = true;
    inline constexpr float kDefaultDiscount = 0.5f;
    inline constexpr std::uint32_t kDefaultFree = 1;

    namespace Detail
    {
        [[nodiscard]] constexpr bool StartsWith(std::string_view s, std::string_view prefix) noexcept
        {
            return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
        }

        /// The gear type columns of rule 1 for a kind; empty for every other kind.
        [[nodiscard]] constexpr bool IsGearTypeColumn(Effect::Kind kind, Effect::Col c) noexcept
        {
            const std::string_view id = Effect::Name(c);
            switch (kind) {
                case Effect::Kind::Weapon: return StartsWith(id, "weapon_type_");
                case Effect::Kind::Ammo: return c == Effect::Col::ammo_arrow || c == Effect::Col::ammo_bolt;
                case Effect::Kind::Armour: return StartsWith(id, "armour_slot_");
                default: return false;
            }
        }
    }

    /// The column an item is clustered on (rules 1 and 2 above), or
    /// Col::_Count when it has none (rule 3: its kind alone). `cap` is cap(i),
    /// the nonzero columns (any order).
    [[nodiscard]] inline Effect::Col ClusterColumn(std::span<const Effect::Value> cap, Effect::Kind kind) noexcept
    {
        using Effect::Col;
        // Rule 1: gear by its type -- the first such column in effects.csv order.
        Col gear = Col::_Count;
        for (const auto& v : cap) {
            if (v.col >= Col::_Count || !(v.v > 0.0f)) continue;
            if (Detail::IsGearTypeColumn(kind, v.col) && (gear == Col::_Count || v.col < gear)) gear = v.col;
        }
        if (gear != Col::_Count) return gear;

        // Rule 2: the largest specific effect; a tie to the earlier column.
        Col best = Col::_Count;
        float bestValue = 0.0f;
        for (const auto& v : cap) {
            if (v.col >= Col::_Count || !(v.v > 0.0f)) continue;
            if (Effect::LevelOf(v.col) != Effect::Level::Specific) continue;
            if (Effect::FamilyOf(v.col) == Col::self_harm) continue;
            if (v.v > bestValue || (v.v == bestValue && v.col < best)) {
                best = v.col;
                bestValue = v.v;
            }
        }
        return best;
    }

    /// Whether a cluster column is exempt (summons; see the header).
    [[nodiscard]] constexpr bool ExemptColumn(Effect::Col c) noexcept
    {
        // TODO(effect-repeat): summons are pinned for later (the user, 2026-12-06).
        return c < Effect::Col::_Count && Effect::FamilyOf(c) == Effect::Col::summon;
    }

    /// The cluster key: kind, column (Col::_Count for "the kind alone") and
    /// cast-at-others, packed; never kExempt for a clustered item.
    [[nodiscard]] constexpr std::uint32_t PackKey(Effect::Kind kind, Effect::Col col, bool atOthers) noexcept
    {
        return ((static_cast<std::uint32_t>(kind) + 1u) << 16) | (atOthers ? 0x8000u : 0u) |
               static_cast<std::uint32_t>(col);
    }

    /// The cluster key of an item: kExempt for a summon (see the header).
    /// `cap` is cap(i), `kind` the catalog entry's kind. An item the catalog
    /// has no entry for gets kExempt from its caller (it has no cap to read).
    [[nodiscard]] inline std::uint32_t KeyOf(std::span<const Effect::Value> cap, Effect::Kind kind) noexcept
    {
        const Effect::Col col = ClusterColumn(cap, kind);
        if (ExemptColumn(col)) return kExempt;
        const bool atOthers = Facets::FromCap(cap, kind).Has(Facets::F::TargetsOthers);
        return PackKey(kind, col, atOthers);
    }

    /// "Spell damage_health_frost", "Spell restore_health (at others)",
    /// "SoulGem -" (the kind alone), "exempt" -- for the log lines.
    [[nodiscard]] inline std::string Describe(std::uint32_t key)
    {
        if (key == kExempt) return "exempt";
        const auto kindIndex = (key >> 16) - 1u;
        const auto col = static_cast<Effect::Col>(key & 0x7FFFu);
        std::string out(kindIndex < static_cast<std::uint32_t>(Effect::Kind::_Count)
                            ? Effect::KindName(static_cast<Effect::Kind>(kindIndex))
                            : std::string_view("?"));
        out += ' ';
        out += col < Effect::Col::_Count ? Effect::Name(col) : std::string_view("-");
        if ((key & 0x8000u) != 0) out += " (at others)";
        return out;
    }

    /// The discount the allocation works with: off (1) when switched off,
    /// else clamped to [0, 1] (NaN stays NaN and reads as off, as the class
    /// cap's).
    [[nodiscard]] inline float EffectiveDiscount(bool on, float discount) noexcept
    {
        return on ? ClampClassCapDiscount(discount) : 1.0f;
    }

    /// The additive term on an item's score when `above` items of its cluster
    /// rank above it on the page: 0 while above < free, then (above - free + 1)
    /// ln d; -inf at d = 0; 0 when the discount is off (d >= 1). The class
    /// cap's arithmetic (ClassCapTerm), on a rank instead of a count.
    [[nodiscard]] inline SlotScore Term(float discount, std::uint32_t free, std::uint32_t above) noexcept
    {
        return ClassCapTerm(discount, free, above);
    }
}
