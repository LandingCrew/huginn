#pragma once

#include "ScorerConfig.h"
#include <SimpleIni.h>
#include <filesystem>

namespace Huginn::Scoring
{
    // =========================================================================
    // DEFAULT VALUES (compile-time constants)
    // =========================================================================
    // Used as fallbacks when INI keys are missing.

    namespace ScorerDefaults
    {
        // R8.1 (0.23.55): the refresh pass (doc 11 decision 4). An active-buff
        // filter lets its item through in the buff's last N seconds, and
        // covered(i)'s left(r) prior is centred there. 0 turns the pass off.
        inline constexpr float REFRESH_PRIOR_SEC = 5.0f;
        inline constexpr float REFRESH_PRIOR_SEC_MAX = 120.0f;

        // Favorites
        inline constexpr const char* FAVORITES_MODE = "Boost";
    }

    // =========================================================================
    // SCORER SETTINGS
    // =========================================================================
    // Singleton that loads [Scoring] fRefreshPriorSec and [Favorites]
    // sFavoritesMode from Data/SKSE/Plugins/Huginn.ini. 0.24.57: the rest of
    // the old [Scoring] / [Favorites] keys fed only the D2 legacy feature and
    // retired with it. ([Scoring] fCoveredPrior and
    // bHoldConditionRegradesInCombat are read by their own owners.)
    //
    // Call BuildConfig() to produce a ScorerConfig struct suitable for
    // UtilityScorer::SetConfig().
    // =========================================================================

    class ScorerSettings
    {
    public:
        static ScorerSettings& GetSingleton()
        {
            static ScorerSettings instance;
            return instance;
        }

        // Load [Scoring]/[Favorites] from an already-parsed INI (parse-once path;
        // Settings::LoadMainIni, over the shipped Huginn.ini, whose values are
        // the defaults).
        void LoadFromIni(const CSimpleIniA& ini);

        // Build a ScorerConfig struct from current settings
        [[nodiscard]] ScorerConfig BuildConfig() const;

    private:
        ScorerSettings() = default;
        ~ScorerSettings() = default;
        ScorerSettings(const ScorerSettings&) = delete;
        ScorerSettings& operator=(const ScorerSettings&) = delete;

        // Helper: parse string to FavoritesMode enum
        [[nodiscard]] static FavoritesMode ParseFavoritesMode(const char* str);

        // --- Refresh pass (R8.1) --- pushed into StateManager on every load
        // (SetRefreshPriorSec), which computes the filters' bits with it.
        float refreshPriorSec = ScorerDefaults::REFRESH_PRIOR_SEC;

        // --- Favorites ---
        FavoritesMode favoritesMode = FavoritesMode::Boost;
    };

}  // namespace Huginn::Scoring
