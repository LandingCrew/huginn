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
// Pure: standard library only (src/core/README.md).
// =============================================================================

#include "core/EffectColumns.h"
#include "core/NeedIds.h"
#include "core/ObviousPairs.h"

#include <array>
#include <cstddef>

namespace Huginn::Core::NeedScope
{
    /// The scoped needs.
    inline constexpr std::array kScoped{ Needs::NeedId::lock_in_crosshair };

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
}
