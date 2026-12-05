#include "ScorerSettings.h"
#include "IniLoad.h"
#include "state/StateManager.h"   // SetRefreshPriorSec (R8.1)

namespace Huginn::Scoring
{
    void ScorerSettings::LoadFromIni(const CSimpleIniA& ini)
    {
        // Refresh pass (R8.1): pushed to the state layer, which computes the
        // active-buff filters' refresh bits on its next magic-effects poll.
        refreshPriorSec = ReadClampedFloat(ini, "Scoring", "fRefreshPriorSec", ScorerDefaults::REFRESH_PRIOR_SEC,
            0.0f, ScorerDefaults::REFRESH_PRIOR_SEC_MAX, "ScorerSettings"sv);
        State::StateManager::GetSingleton().SetRefreshPriorSec(refreshPriorSec);

        const char* modeStr = ini.GetValue("Favorites", "sFavoritesMode", ScorerDefaults::FAVORITES_MODE);
        favoritesMode = ParseFavoritesMode(modeStr);

        logger::info("[ScorerSettings] Loaded: favorites={}, refreshPrior={:.1f}s",
            favoritesMode == FavoritesMode::Boost ? "Boost" :
                favoritesMode == FavoritesMode::Off ? "Off" : "Suppress",
            refreshPriorSec);
    }

    ScorerConfig ScorerSettings::BuildConfig() const
    {
        ScorerConfig cfg;
        cfg.favoritesMode = favoritesMode;
        return cfg;
    }

    FavoritesMode ScorerSettings::ParseFavoritesMode(const char* str)
    {
        if (_stricmp(str, "Off") == 0) return FavoritesMode::Off;
        if (_stricmp(str, "Suppress") == 0) return FavoritesMode::Suppress;
        return FavoritesMode::Boost;  // Default
    }

}  // namespace Huginn::Scoring
