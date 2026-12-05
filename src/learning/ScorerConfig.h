#pragma once

namespace Huginn::Scoring
{
    // =============================================================================
    // FAVORITES MODE - How player-favorited items are treated
    // =============================================================================
    enum class FavoritesMode : uint8_t
    {
        Boost,      // A favourite's b forgets slower ([Favorites] fFavoriteLifeMult, the choice learner's battery)
        Off,        // Ignore favorites flag entirely (neutral scoring)
        Suppress    // Skip favorited items from recommendations (they're already accessible)
    };

    // =============================================================================
    // SCORER CONFIGURATION - what the live pipeline reads of [Favorites]
    // =============================================================================
    // 0.24.57: the old engine's scoring parameters (the confidence lambda,
    // exploration, the correlation bonuses, the potion multiplier, the floors'
    // thresholds and cold start, the favourites boost) fed only the D2 legacy
    // feature and retired with it, INI keys and all. The favourites mode is
    // what is left: the favorite_suppressed filter and the choice learner's
    // battery read it.
    struct ScorerConfig
    {
        FavoritesMode favoritesMode = FavoritesMode::Boost;
    };

    // =============================================================================
    // DEFAULT CONFIGURATION
    // =============================================================================
    inline constexpr ScorerConfig DefaultScorerConfig{};

}  // namespace Huginn::Scoring
