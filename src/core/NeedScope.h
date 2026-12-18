#pragma once

// =============================================================================
// NEED SCOPE -- needs whose weights reach only their own effects (0.24.43)
// =============================================================================
// A scoped need's theta[k][j] counts only for the columns effects.csv names
// as its obvious pairs (core/ObviousPairs.h); every other weight of its row is
// left out of the score, the explanation and the update. The weight itself
// stays in the model (the bootstrap's and the cosave's); it is just not read.
//
// lock_in_crosshair: only utility_unlock and fortify_skill_lockpicking. Its
// learned weights on timing_instant (+0.50), delivery_self (+0.43) and
// school_alteration (+0.55) raised every instant, self-cast or Alteration item
// whenever a lock came into the crosshair: a sword, Accelerate on Self,
// Healing Aura on Self (2026-11-30 22:12:22), so each glance on or off a lock
// reshuffled three or four keys at once (22:12:42, 22:13:05, 22:13:15; about
// 36 changes a minute in a room full of locks).
//
// weapon_charge_deficit (0.24.46): only soulgem_charge, a filled soul gem.
// weapon_enchanted was an obvious pair (bootstrap weight 1.51) and every
// other column of the row could learn, so a drained weapon raised every
// enchanted weapon carried: the Apprentice staff in hand at 23% put the full
// Staff of Open Novice Lock at rank 2 with the label "Low Charge"
// (2026-12-01 08:14:44). The drained weapon is enchanted too; the pair is
// gone from effects.csv and the scope keeps the rest of the row unread.
//
// Which needs are scoped (0.24.44): needs.csv's `scope` column ("obvious"),
// generated into NeedIds.h's `scoped` flag (tools/needs/make_need_ids.py).
// The offline fit reads the same column (tools/fit/fitlib.py scoped_needs), so
// a refit neither scores nor learns the weights the game leaves out.
//
// The hand needs (0.24.69): what is in hand (hands_empty and the eleven
// loadout_* needs; needs.csv scope "hand") reach no narcotic, in any column.
// 0.24.66 took the narcotic out of skill_matches_hand, but the hand needs'
// own weights still lifted a Skooma: with a battleaxe drawn, out of a fight,
// Skooma ranked first at mu +5.05 (2026-12-18 09:54:48; loadout_two_handed x
// fortify_skill_two_handed +3.32, x fortify_vital_stamina +2.72), above every
// carry-weight potion, and its 30 minutes of -100 maximum magicka and stamina
// had no weight against it. A drug is not what a weapon asks for; a need that
// does ask for one of its effects (stamina_deficit, in_combat) still reads it.
// The rule is per item, so the score keeps a second set of column sums
// without the hand needs (core/ChoiceScore.h Tick: the narcotic view), the
// update gives the hand needs' rows a narcotic's attributes as 0
// (core/ChoiceUpdate.h), and the explanations skip the pair (ReachesItem).
// The offline fit applies the same rule (tools/fit/fitlib.py hand_needs).
//
// Pure: standard library only (src/core/README.md).
// =============================================================================

#include "core/EffectColumns.h"
#include "core/NeedIds.h"
#include "core/ObviousPairs.h"

#include <array>
#include <cstddef>

namespace Huginn::Core::NeedScope
{
    namespace Detail
    {
        consteval std::size_t CountScoped()
        {
            std::size_t n = 0;
            for (const auto& info : Needs::kNeeds) n += info.scoped ? 1 : 0;
            return n;
        }

        consteval std::array<Needs::NeedId, CountScoped()> BuildScoped()
        {
            std::array<Needs::NeedId, CountScoped()> out{};
            std::size_t s = 0;
            for (std::size_t k = 0; k < Needs::kNeedCount; ++k) {
                if (Needs::kNeeds[k].scoped) out[s++] = static_cast<Needs::NeedId>(k);
            }
            return out;
        }
    }

    /// The scoped needs: needs.csv scope "obvious", in csv order.
    inline constexpr auto kScoped = Detail::BuildScoped();

    namespace Detail
    {
        using Row = std::array<bool, Effect::kColumnCount>;

        consteval std::array<Row, kScoped.size()> Build()
        {
            std::array<Row, kScoped.size()> out{};
            for (std::size_t s = 0; s < kScoped.size(); ++s) {
                for (const auto& p : Obvious::kPairs) {
                    if (p.need == kScoped[s] && p.sign != 0) out[s][static_cast<std::size_t>(p.col)] = true;
                }
            }
            return out;
        }

        inline constexpr auto kReach = Build();

        [[nodiscard]] constexpr int IndexOf(std::size_t k) noexcept
        {
            for (std::size_t s = 0; s < kScoped.size(); ++s) {
                if (static_cast<std::size_t>(kScoped[s]) == k) return static_cast<int>(s);
            }
            return -1;
        }
    }

    /// Whether need k is scoped.
    [[nodiscard]] constexpr bool Scoped(std::size_t k) noexcept { return Detail::IndexOf(k) >= 0; }

    /// Whether theta[k][j] counts: always for an unscoped need; for a scoped
    /// one, only on its obvious pairs' columns.
    [[nodiscard]] constexpr bool Reaches(std::size_t k, std::size_t j) noexcept
    {
        const int s = Detail::IndexOf(k);
        return s < 0 || (j < Effect::kColumnCount && Detail::kReach[static_cast<std::size_t>(s)][j]);
    }

    /// Whether need k reads what is in hand (needs.csv scope "hand", 0.24.69):
    /// its weights reach no narcotic.
    [[nodiscard]] constexpr bool Hand(std::size_t k) noexcept
    {
        return k < Needs::kNeedCount && Needs::kNeeds[k].hand;
    }

    /// Whether theta[k][j] counts for an item: Reaches, and never a hand
    /// need's on a narcotic (0.24.69).
    [[nodiscard]] constexpr bool ReachesItem(std::size_t k, std::size_t j, bool narcotic) noexcept
    {
        return Reaches(k, j) && !(narcotic && Hand(k));
    }
}
