#include "WeaponClassifier.h"
#include "Config.h"

namespace Huginn::Weapon
{
   WeaponData WeaponClassifier::ClassifyWeapon(RE::TESObjectWEAP* weapon) const
   {
      if (!weapon) {
      // E6 (v0.7.21): Standardized to warn - null input is caller error, not system error
      logger::warn("ClassifyWeapon called with null weapon"sv);
      return WeaponData{};
      }

      WeaponData data{};
      data.formID = weapon->GetFormID();
      data.name = weapon->GetName();
      if (data.name.empty()) {
      // Some modded weapons lack a display name — fall back to editor ID
      const char* editorID = weapon->GetFormEditorID();
      if (editorID && editorID[0]) {
        data.name = editorID;
      }
      }

      // Reject weapons with empty names (both display name and editor ID are missing)
      // debug, not warn: AddWeapon logs the one release-visible warn per rejected weapon
      if (data.name.empty()) {
      logger::debug("Rejecting weapon with empty name: FormID={:08X}"sv, data.formID);
      return WeaponData{};
      }

      // STEP 1: Determine weapon type
      data.type = DetermineWeaponType(weapon);

      // STEP 3: Get combat stats
      // The classifier is handed a BASE FORM and nothing else, so damage starts
      // as the untempered number and temperFactor stays 1.0. WeaponRegistry
      // applies the per-stack ExtraHealth once it has scanned the instance.
      data.baseDamage = GetBaseDamage(weapon);
      data.damage = data.baseDamage;
      data.speed = GetSpeed(weapon);
      data.reach = GetReach(weapon);

      // STEP 4: Get enchantment info
      // Staves are inherently enchanted but don't use formEnchanting,
      // so GetEnchantment() returns nullptr for them.
      auto* enchantment = GetEnchantment(weapon);
      data.hasEnchantment = (enchantment != nullptr) ||
                            (data.type == WeaponType::Staff);
      if (data.hasEnchantment) {
      // Placeholder full charge — WeaponRegistry::ExtractWeaponMetadata overwrites
      // this with the real charge read from the inventory entry's ExtraCharge.
      data.currentCharge = 1.0f;
      data.maxCharge = 1.0f;
      }

      logger::trace("Classified weapon: {}"sv, data.ToString());
      return data;
   }

   AmmoData WeaponClassifier::ClassifyAmmo(RE::TESAmmo* ammo) const
   {
      if (!ammo) {
      logger::error("ClassifyAmmo called with null ammo"sv);
      return AmmoData{};
      }

      AmmoData data{};
      data.formID = ammo->GetFormID();
      data.name = ammo->GetName();

      // STEP 1: Determine ammo type
      data.type = DetermineAmmoType(ammo);

      // STEP 3: Get damage
      data.baseDamage = ammo->GetRuntimeData().data.damage;

      // STEP 4: Check for enchantment (ammo inherits from TESEnchantableForm)
      auto* enchantable = ammo->As<RE::TESEnchantableForm>();
      data.hasEnchantment = enchantable && enchantable->formEnchanting;

      logger::trace("Classified ammo: {}"sv, data.ToString());
      return data;
   }

   // =============================================================================
   // TYPE DETERMINATION
   // =============================================================================

   WeaponType WeaponClassifier::DetermineWeaponType(RE::TESObjectWEAP* weapon) const
   {
      if (!weapon) return WeaponType::Unknown;

      auto weaponType = weapon->GetWeaponType();

      switch (weaponType) {
      // One-handed melee
      case RE::WEAPON_TYPE::kOneHandSword:  return WeaponType::OneHandSword;
      case RE::WEAPON_TYPE::kOneHandAxe:    return WeaponType::OneHandAxe;
      case RE::WEAPON_TYPE::kOneHandMace:   return WeaponType::OneHandMace;
      case RE::WEAPON_TYPE::kOneHandDagger: return WeaponType::OneHandDagger;

      // Two-handed melee
      case RE::WEAPON_TYPE::kTwoHandSword:  return WeaponType::TwoHandSword;
      case RE::WEAPON_TYPE::kTwoHandAxe:    return WeaponType::TwoHandAxe;

      // Ranged
      case RE::WEAPON_TYPE::kBow:           return WeaponType::Bow;
      case RE::WEAPON_TYPE::kCrossbow:      return WeaponType::Crossbow;

      // Special
      case RE::WEAPON_TYPE::kStaff:         return WeaponType::Staff;

      // Hand to hand is a real weapon type with no Huginn equivalent, and
      // "Unarmed" is a form the player always has. Answering Unknown is right;
      // WARNING about it three times a session is not, because a warn says
      // something unexpected happened and nothing did. Named here so the
      // default arm keeps meaning "a type nobody has seen before".
      case RE::WEAPON_TYPE::kHandToHandMelee:
      return WeaponType::Unknown;

      default:
      logger::warn("Unknown weapon type {:d} for weapon: {}"sv,
        static_cast<int>(weaponType), weapon->GetName());
      return WeaponType::Unknown;
      }
   }

   AmmoType WeaponClassifier::DetermineAmmoType(RE::TESAmmo* ammo) const
   {
      if (!ammo) return AmmoType::Unknown;

      // Check if it's a bolt (crossbow ammo)
      if (ammo->IsBolt()) {
      return AmmoType::Bolt;
      }

      // Default to arrow
      return AmmoType::Arrow;
   }

   // =============================================================================
   // ENCHANTMENT ANALYSIS
   // =============================================================================

   RE::EnchantmentItem* WeaponClassifier::GetEnchantment(RE::TESObjectWEAP* weapon) const
   {
      if (!weapon) return nullptr;

      // Check if weapon is enchantable and has an enchantment
      auto* enchantable = weapon->As<RE::TESEnchantableForm>();
      if (enchantable && enchantable->formEnchanting) {
      return enchantable->formEnchanting;
      }

      return nullptr;
   }

   // =============================================================================
   // COMBAT STATS
   // =============================================================================

   float WeaponClassifier::GetBaseDamage(RE::TESObjectWEAP* weapon) const
   {
      if (!weapon) return 0.0f;

      // Get attack damage from weapon
      return static_cast<float>(weapon->GetAttackDamage());
   }

   float WeaponClassifier::GetSpeed(RE::TESObjectWEAP* weapon) const
   {
      if (!weapon) return 1.0f;

      // Speed is stored in weapon data - access directly
      // TESObjectWEAP inherits from TESAttackDamageForm
      return weapon->weaponData.speed;
   }

   float WeaponClassifier::GetReach(RE::TESObjectWEAP* weapon) const
   {
      if (!weapon) return 1.0f;

      // Reach is stored in weapon data - access directly
      return weapon->weaponData.reach;
   }
}
