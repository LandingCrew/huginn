#pragma once

#include "WeaponData.h"

namespace Huginn::Weapon
{
   // =============================================================================
   // WEAPON CLASSIFIER (v0.7.6)
   // =============================================================================
   // Reads weapon and ammo forms from the game into WeaponData / AmmoData:
   // the type (RE::WEAPON_TYPE), damage, speed, reach and enchantment.
   // 0.24.57: the tags (combat style, silver / daedric / bound, the
   // enchantment's element and effects, NeedsCharge) fed only the old engine
   // (D2) and the debug views, and retired with it.
   // =============================================================================

   class WeaponClassifier
   {
   public:
      WeaponClassifier() = default;
      ~WeaponClassifier() = default;

      // =============================================================================
      // PRIMARY CLASSIFICATION METHODS
      // =============================================================================

      /**
       * @brief Classify a weapon from its SKSE object
       * @param weapon The weapon to classify
       * @return WeaponData with type and combat stats
       */
      [[nodiscard]] WeaponData ClassifyWeapon(RE::TESObjectWEAP* weapon) const;

      /**
       * @brief Classify ammunition from its SKSE object
       * @param ammo The ammo to classify
       * @return AmmoData with type and damage
       */
      [[nodiscard]] AmmoData ClassifyAmmo(RE::TESAmmo* ammo) const;

   private:
      // =============================================================================
      // TYPE DETERMINATION
      // =============================================================================

      /**
       * @brief Map RE::WEAPON_TYPE to our WeaponType enum
       * @param weapon The weapon to classify
       * @return WeaponType matching the weapon's game type
       */
      [[nodiscard]] WeaponType DetermineWeaponType(RE::TESObjectWEAP* weapon) const;

      /**
       * @brief Determine ammo type (Arrow vs Bolt)
       * @param ammo The ammo to classify
       * @return AmmoType::Arrow or AmmoType::Bolt
       */
      [[nodiscard]] AmmoType DetermineAmmoType(RE::TESAmmo* ammo) const;

      // =============================================================================
      // ENCHANTMENT ANALYSIS
      // =============================================================================

      /**
       * @brief Get enchantment from a weapon
       * @param weapon The weapon to check
       * @return Enchantment if present, nullptr otherwise
       */
      [[nodiscard]] RE::EnchantmentItem* GetEnchantment(RE::TESObjectWEAP* weapon) const;

      // =============================================================================
      // COMBAT STATS
      // =============================================================================

      /**
       * @brief Get base damage value (unmodified by skills/perks)
       * @param weapon The weapon to check
       * @return Base damage from weapon form
       */
      [[nodiscard]] float GetBaseDamage(RE::TESObjectWEAP* weapon) const;

      /**
       * @brief Get attack speed multiplier
       * @param weapon The weapon to check
       * @return Speed multiplier (1.0 = normal)
       */
      [[nodiscard]] float GetSpeed(RE::TESObjectWEAP* weapon) const;

      /**
       * @brief Get weapon reach
       * @param weapon The weapon to check
       * @return Reach multiplier (1.0 = normal)
       */
      [[nodiscard]] float GetReach(RE::TESObjectWEAP* weapon) const;
   };
}
