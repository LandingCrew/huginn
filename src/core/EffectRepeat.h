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
// the LEADER of each (kind, primary effect) -- the first `iEffectFreeSlots`
// items of the cluster's order -- keeps its full score; each further item of
// that kind and effect competes at + ln d, + 2 ln d, ... (`[SlotLocker]
// fEffectRepeatDiscount` = d on exp(score), the class cap's arithmetic:
// ClassCapTerm), by its place in that order. The order is the page's memory
// (PageMemory::effectOrder, the leader map), not what the page shows and not
// the scores alone: the leaders keep the lead while no item below beats the
// weakest of them by the lead's margin, ln(1 + fChallengerMargin) with the
// margin in [0.25, 1] (0.405 at the default; LeadMargin), and each place below
// the same way against the best item under it -- so the leader trails the
// cluster's best by at most that margin. An item that is not a ranked row for
// a while (used up, filtered) keeps its place, uncounted, for
// fHomeKeyMemorySec (at least kMinAbsenceSec); an emptied order (a page
// switch) starts from the items the page's keys hold. Every term is decided once per run, before the
// allocation places anything. So the leader keeps its full score through an
// override on its key, the wildcard's seat or a cast that equips it; a twin's
// score wobbling past it re-rates nobody (review, 2026-12-06: a twin order
// flip moved a key F1 -> X -> F1); and nothing placed or given way during a
// run re-rates another row (second review: a holder discounted for a twin
// that gave way later in the pass, a 2-3 key cascade). The allocation
// (core/SlotAllocCore.h Engine::DecideEffectTerms) applies it; this file says
// which items share an effect.
//
// The CLUSTER KEY of an item, from cap(i) (the effect catalog's columns,
// core/EffectColumns.h), its catalog kind and its PRIMARY EFFECT:
//
//   1. Gear is clustered by what it is, not by its enchantment: a weapon by its
//      first weapon_type_* column (a fire sword and a frost sword are two
//      swords), ammo by ammo_arrow / ammo_bolt, armour by its first
//      armour_slot_* column. A staff has no weapon_type_* column and falls to 2.
//   2. Everything else (and gear without such a column): its PRIMARY EFFECT,
//      the column of its costliest kept effect row -- the game's own
//      per-effect cost (EffectRow::cost), the effect MagicItem::
//      GetCostliestEffectItem picks and that sets a spell's school and icon
//      (core/EffectMapper.h CostliestColumn, carried on the catalog entry).
//      Resolved to a column cap(i) holds: a specific the item has is itself;
//      a family, or a specific cap(i) moved elsewhere (a heal cast at someone
//      else is restore_health_other), is the largest specific of that family
//      in cap(i) (a tie to the column first in effects.csv), else the column
//      itself. Not cap(i)'s largest value: cap(i) is a percentile within each
//      column's own population or a presence 1, so a weak rider in a small
//      population (Eruption's stagger, Frostbite's slow) outranked the
//      damage, and the 0.24.61 draft clustered fire and shock spells by their
//      stagger (the adversarial review, 2026-12-06).
//   3. No kept row with a cost (an old dump; a perk-only item): the
//      specific-level column with the largest value in cap(i), a tie to the
//      column first in effects.csv, the self_harm family skipped (what a
//      consumable costs its user, not what it is for).
//   4. An item with none of these (a soul gem, a torch, an effect-less item
//      the catalog knows) is clustered by its kind alone.
//
// The key is (kind, that column, cast at someone else): a spell, a scroll, a
// staff (kind Weapon), a potion, a poison and a food are different kinds, so
// Ice Spike and a Scroll of Ice Spike are not repeats of each other. "Cast at
// someone else" is the TargetsOthers facet (core/CapFacets.h), as the combat
// upsert's one-answer rule reads it (core/CombatUpsert.h AnswerAtOthers): Fire
// Shell on Target is not a repeat of Fire Shell on Self.
//
// EXEMPT (key 0: never discounted, never counted):
//   - summons -- a cluster column in the summon family (creatures,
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

#include <cmath>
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

    namespace Detail
    {
        /// The largest specific column of cap(i) (within `family` when it is
        /// not _Count), the self_harm family skipped; a tie to the earlier
        /// column; _Count when there is none.
        [[nodiscard]] inline Effect::Col LargestSpecific(std::span<const Effect::Value> cap,
            Effect::Col family = Effect::Col::_Count) noexcept
        {
            using Effect::Col;
            Col best = Col::_Count;
            float bestValue = 0.0f;
            for (const auto& v : cap) {
                if (v.col >= Col::_Count || !(v.v > 0.0f)) continue;
                if (Effect::LevelOf(v.col) != Effect::Level::Specific) continue;
                if (Effect::FamilyOf(v.col) == Col::self_harm) continue;
                if (family != Col::_Count && Effect::FamilyOf(v.col) != family) continue;
                if (v.v > bestValue || (v.v == bestValue && v.col < best)) {
                    best = v.col;
                    bestValue = v.v;
                }
            }
            return best;
        }
    }

    /// The column an item is clustered on (rules 1-3 above), or Col::_Count
    /// when it has none (rule 4: its kind alone). `cap` is cap(i), the nonzero
    /// columns (any order); `primary` the column of its costliest kept effect
    /// row (CatalogEntry::costliest), _Count when unknown.
    [[nodiscard]] inline Effect::Col ClusterColumn(std::span<const Effect::Value> cap, Effect::Kind kind,
        Effect::Col primary) noexcept
    {
        using Effect::Col;
        // Rule 1: gear by its type -- the first such column in effects.csv order.
        Col gear = Col::_Count;
        for (const auto& v : cap) {
            if (v.col >= Col::_Count || !(v.v > 0.0f)) continue;
            if (Detail::IsGearTypeColumn(kind, v.col) && (gear == Col::_Count || v.col < gear)) gear = v.col;
        }
        if (gear != Col::_Count) return gear;

        // Rule 2: the primary effect, resolved to a column cap(i) holds.
        if (primary < Col::_Count && Effect::IsEffect(primary) && primary != Col::self_harm &&
            Effect::FamilyOf(primary) != Col::self_harm) {
            const bool specific = Effect::LevelOf(primary) == Effect::Level::Specific;
            if (specific) {
                for (const auto& v : cap) {
                    if (v.col == primary && v.v > 0.0f) return primary;
                }
            }
            const Col family = specific ? Effect::FamilyOf(primary) : primary;
            if (family != Col::_Count) {
                const Col inFamily = Detail::LargestSpecific(cap, family);
                if (inFamily != Col::_Count) return inFamily;
            }
            return primary;
        }

        // Rule 3: the largest specific effect; a tie to the earlier column.
        return Detail::LargestSpecific(cap);
    }

    /// Whether a cluster column is exempt (summons; see the header).
    [[nodiscard]] constexpr bool ExemptColumn(Effect::Col c) noexcept
    {
        // TODO(effect-repeat): summons are pinned for later (the user, 2026-12-06).
        return c < Effect::Col::_Count && (c == Effect::Col::summon || Effect::FamilyOf(c) == Effect::Col::summon);
    }

    /// The cluster key: kind, column (Col::_Count for "the kind alone") and
    /// cast-at-others, packed; never kExempt for a clustered item.
    [[nodiscard]] constexpr std::uint32_t PackKey(Effect::Kind kind, Effect::Col col, bool atOthers) noexcept
    {
        return ((static_cast<std::uint32_t>(kind) + 1u) << 16) | (atOthers ? 0x8000u : 0u) |
               static_cast<std::uint32_t>(col);
    }

    /// The cluster key of an item: kExempt for a summon (see the header).
    /// `cap` is cap(i), `kind` the catalog entry's kind, `primary` its
    /// costliest kept effect's column (CatalogEntry::costliest), `atOthers`
    /// its TargetsOthers facet (the caller has the facets already). An item
    /// the catalog has no entry for gets kExempt from its caller (it has no
    /// cap to read).
    [[nodiscard]] inline std::uint32_t KeyOf(std::span<const Effect::Value> cap, Effect::Kind kind,
        Effect::Col primary, bool atOthers) noexcept
    {
        const Effect::Col col = ClusterColumn(cap, kind, primary);
        if (ExemptColumn(col)) return kExempt;
        return PackKey(kind, col, atOthers);
    }

    /// The same, reading TargetsOthers off cap(i) (tests, tools).
    [[nodiscard]] inline std::uint32_t KeyOf(std::span<const Effect::Value> cap, Effect::Kind kind,
        Effect::Col primary = Effect::Col::_Count) noexcept
    {
        return KeyOf(cap, kind, primary, Facets::FromCap(cap, kind).Has(Facets::F::TargetsOthers));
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

    /// The smallest discount the allocation works with: x0.01 (-4.6 on mu),
    /// in effect "never a second of an effect while anything else is left".
    /// A floor, not 0: at 0 the term is -inf, and -inf - -inf (a log line's
    /// class part, a challenger against a holder both at -inf) is NaN.
    inline constexpr float kMinDiscount = 0.01f;

    /// The discount the allocation works with: off (1) when switched off,
    /// else clamped to [kMinDiscount, 1]; NaN reads as off.
    [[nodiscard]] inline float EffectiveDiscount(bool on, float discount) noexcept
    {
        if (!on || std::isnan(discount)) return 1.0f;
        return discount < kMinDiscount ? kMinDiscount : (discount > 1.0f ? 1.0f : discount);
    }

    /// The lead's margin (core/SlotAllocCore.h DecideEffectTerms): a row takes
    /// a tier of its cluster's order when its raw score beats the weakest row
    /// in it by ln(1 + m), m = [SlotLocker] fChallengerMargin clamped to
    /// [kLeadMarginMin, kLeadMarginMax] (0.22-0.69 on mu; 0.405 at the default
    /// 0.5). Below the range near-tied twins (median gap 0.065) trade the lead
    /// on every wobble, and each trade re-rates two rows by ln d; above it a
    /// twin twice as likely to be picked stays behind. NaN reads as 0.5.
    inline constexpr float kLeadMarginMin = 0.25f;
    inline constexpr float kLeadMarginMax = 1.0f;
    [[nodiscard]] inline double LeadMargin(float challengerMargin) noexcept
    {
        float m = std::isnan(challengerMargin) ? 0.5f : challengerMargin;
        m = m < kLeadMarginMin ? kLeadMarginMin : (m > kLeadMarginMax ? kLeadMarginMax : m);
        return LogHoldMargin(m);
    }

    /// A row of the order that is not a ranked row keeps its place for
    /// [SlotLocker] fHomeKeyMemorySec, and never less than this: at 0 a cast
    /// that briefly filters the leader would hand the lead to its twin for good.
    inline constexpr double kMinAbsenceSec = 10.0;

    /// The additive term on an item's score when `above` items of its cluster
    /// stand ahead of it in the cluster order: 0 while above < free (free < 1 reads as
    /// 1), then (above - free + 1) ln d; 0 when the discount is off (d >= 1). The class
    /// cap's arithmetic (ClassCapTerm), on a rank instead of a count.
    [[nodiscard]] inline SlotScore Term(float discount, std::uint32_t free, std::uint32_t above) noexcept
    {
        // At least one of each effect is always free: 0 (a snapshot's EFF line,
        // an Input built by hand) would discount the best of each effect too.
        return ClassCapTerm(discount, free < 1u ? 1u : free, above);
    }
}
