#pragma once

#include "ItemData.h"

namespace Huginn::Item
{
   // ItemClassifier reads alchemy items (potions, poisons, food) and soul gems
   // into ItemData: the game's type, magnitude, duration and value, and a soul
   // gem's soul. 0.24.57: the tags, element and fortify skills, and the
   // corrections file for them, fed only the old engine (D2) and retired
   // with it.
   class ItemClassifier
   {
   public:
      ItemClassifier() = default;
      ~ItemClassifier() = default;

      // Classify an alchemy item from its SKSE object
      // Returns ItemData with the detected type and metadata
      [[nodiscard]] ItemData ClassifyItem(RE::AlchemyItem* item) const;

      // Classify a soul gem from its SKSE object (v0.7.10)
      // Note: Soul gems are NOT cached (classification is trivial, cache overhead not worth it)
      [[nodiscard]] static ItemData ClassifySoulGem(RE::TESSoulGem* soulGem) noexcept;

      // CC Survival's Update.esm food effects (hunger 0x2EE1-0x2EE4; Restore
      // Cold 0x2EE5, Fortify Warmth 0x2EE6), matched by FormID.
      [[nodiscard]] static bool IsSurvivalHungerEffect(const RE::EffectSetting* effect) noexcept;
      [[nodiscard]] static bool IsSurvivalColdEffect(const RE::EffectSetting* effect) noexcept;

   private:
      // Determine primary item type using API-first approach
      [[nodiscard]] static ItemType DetermineItemType(RE::AlchemyItem* item) noexcept;

      // Survival food by its effects or keywords (CC Survival, SunHelm,
      // Frostfall / CACO / OCF): the type's fallback when the API says nothing
      [[nodiscard]] static bool HasSurvivalFoodEffect(const RE::AlchemyItem* item) noexcept;

      // A cure, a restore of a vital (not a fortify of the same one), a
      // resistance or a hostile effect (damage, paralysis, frenzy, fear,
      // slow): what the old classifier's tag order typed a potion or poison
      // BEFORE it reached the survival food tags. An unflagged item with one
      // of these stays a potion even with a survival effect (LoreRim: Elixir
      // of Blood, Restore Health and vampire hunger; Potion of Morwha's Grace,
      // cures and Restore Cold).
      [[nodiscard]] static bool HasPotionFirstEffect(const RE::AlchemyItem* item, std::string_view name) noexcept;

      // Get the effect with the highest magicka cost (primary/defining effect)
      [[nodiscard]] static RE::Effect* GetCostliestEffect(const RE::AlchemyItem* item) noexcept;

      // Get magnitude of the costliest effect
      [[nodiscard]] static float GetPrimaryMagnitude(const RE::AlchemyItem* item) noexcept;

      // Get duration of the costliest effect
      [[nodiscard]] static float GetPrimaryDuration(const RE::AlchemyItem* item) noexcept;

      // Check if a food item is actually an alcoholic beverage
      // Two-tier detection: keyword check (mod support), then name fallback
      [[nodiscard]] static bool IsAlcohol(const RE::AlchemyItem* item, std::string_view name) noexcept;

      // Helper: Check if item name contains keyword (case-insensitive)
      [[nodiscard]] static bool NameContains(std::string_view name, std::string_view keyword) noexcept;

      // Helper: Check if item has a specific keyword by EditorID
      [[nodiscard]] bool HasKeyword(const RE::AlchemyItem* item, std::string_view keywordEditorID) const noexcept;

      // Helper: Check a keyword form directly — linear scan with early exit.
      // Allocation-free (replaces BuildKeywordSet, which heap-allocated an
      // unordered_set per call, up to 4x per item during registry rebuilds).
      // Item keyword counts are tiny (1-5), so scanning beats hashing.
      [[nodiscard]] static bool HasKeyword(
      const RE::BGSKeywordForm* keywordForm, std::string_view keywordEditorID) noexcept;

      // What a beneficial effect on Health/Magicka/Stamina says it does, by
      // its vanilla alchemy keyword. Unknown = no keyword either way (or not
      // a vital), and every caller then keeps its behaviour from before.
      enum class VitalEffect { Unknown, Restore, Fortify };
      [[nodiscard]] static VitalEffect ClassifyVitalEffect(
      const RE::EffectSetting* mgef, RE::ActorValue av) noexcept;

      // Helper: Check if item is a soul gem (v0.7.8)
      [[nodiscard]] static bool HasSoulGemKeyword(const RE::AlchemyItem* item) noexcept;
   };
}
