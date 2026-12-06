#pragma once

// =============================================================================
// DARK LEVEL -- one setting for how dark counts as dark (0.24.58)
// =============================================================================
// [Candidates] fDarkLightLevel is the light (0 pitch black, 1 daylight) below
// which it is dark. Two things read it: the not_dark gate (StateManager's dark
// gate; it filters torches only) and the darkness need, which ranks Night Eye
// and the light spells as well as torches. The need's curve reads 1 - light,
// so its centre is 1 - fDarkLightLevel: the need crosses 0.5 at the light
// where the gate turns dark. Until 0.24.58 the need's centre was the csv's
// 0.65 whatever the setting said, so a player who raised the setting for a
// bright load order moved the torch gate but not the need the ranking reads.
//
// A [Needs] darkness line that differs from the csv's curve is the player's
// own and wins whole (NeedSettings warns when it overrides a moved level). At the default level the csv curve is kept bit for bit
// (1 - 0.35f is not 0.65f in float), so the shipped settings score as before.
// =============================================================================

#include "core/ResponseCurve.h"

#include <algorithm>
#include <cmath>

namespace Huginn::Core::Needs
{
    inline constexpr float kDarkLevelDefault = 0.35f;
    inline constexpr float kDarkLevelMin = 0.05f;
    inline constexpr float kDarkLevelMax = 0.95f;

    /// The darkness need's curve. `iniCurve`: the [Needs] darkness line as read
    /// (the shipped line when the player wrote none); `csvCurve`: needs.csv's;
    /// `level`: fDarkLightLevel. A non-finite level reads the default; one out
    /// of range is clamped.
    [[nodiscard]] inline Curve DarknessCurve(const Curve& iniCurve, const Curve& csvCurve, float level) noexcept
    {
        if (iniCurve != csvCurve) return iniCurve;
        if (!std::isfinite(level)) return csvCurve;
        level = std::clamp(level, kDarkLevelMin, kDarkLevelMax);
        if (level == kDarkLevelDefault) return csvCurve;
        Curve c = csvCurve;
        c.p1 = 1.0f - level;
        return c;
    }
}
