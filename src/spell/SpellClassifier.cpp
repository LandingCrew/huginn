#include "SpellClassifier.h"

namespace Huginn::Spell
{
   SpellData SpellClassifier::ClassifySpell(RE::SpellItem* spell) const
   {
      if (!spell) {
      logger::error("ClassifySpell called with null spell"sv);
      return SpellData{};
      }

      SpellData data{};
      data.formID = spell->GetFormID();
      data.name = spell->GetName();

      // OPTIMIZATION (v0.7.19): Compute costliest effect ONCE for all helpers
      RE::Effect* costliestEffect = GetCostliestEffect(spell);
      RE::EffectSetting* primaryEffect = costliestEffect ? costliestEffect->baseEffect : nullptr;

      data.school = DetermineMagicSchool(costliestEffect);
      data.baseCost = GetBaseCost(spell);
      data.isConcentration = IsConcentration(spell);
      data.range = GetEffectiveRange(spell, primaryEffect);  // reuse pre-computed effect

      return data;
   }

   uint32_t SpellClassifier::GetBaseCost(RE::SpellItem* spell) const
   {
      if (!spell) return 0;

      // Get the base cost from the spell
      // This is unmodified by perks or enchantments
      return static_cast<uint32_t>(spell->CalculateMagickaCost(nullptr));
   }

   bool SpellClassifier::IsConcentration(RE::SpellItem* spell) const
   {
      if (!spell) return false;

      // Check spell casting type
      return spell->GetCastingType() == RE::MagicSystem::CastingType::kConcentration;
   }

   float SpellClassifier::GetEffectiveRange(RE::SpellItem* spell, RE::EffectSetting* primaryEffect) const
   {
      if (!spell) return 0.0f;

      // Get delivery type to determine range
      const auto delivery = spell->GetDelivery();

      switch (delivery) {
      case RE::MagicSystem::Delivery::kSelf:
      case RE::MagicSystem::Delivery::kTouch:
      return 0.0f;  // Melee range

      case RE::MagicSystem::Delivery::kAimed:
      case RE::MagicSystem::Delivery::kTargetActor:
      case RE::MagicSystem::Delivery::kTargetLocation:
      {
        // Check for projectile data to get actual range.
        // OPTIMIZATION (v0.7.19): primaryEffect is the caller's pre-computed
        // costliest effect — avoids a redundant GetCostliestEffect() pass.
        if (primaryEffect && primaryEffect->data.projectileBase) {
           // Use projectile range if available
           return primaryEffect->data.projectileBase->data.range;
        }
        // Default long range for aimed spells
        return 4096.0f;  // ~64 meters
      }

      default:
      return 0.0f;
      }
   }

   RE::Effect* SpellClassifier::GetCostliestEffect(RE::SpellItem* spell) const
   {
      if (!spell || spell->effects.empty()) return nullptr;

      RE::Effect* costliestEffect = nullptr;
      RE::Effect* firstValidEffect = nullptr;  // L3 (v0.7.21): Track during main loop
      float highestCost = -1.0f;

      for (auto* effect : spell->effects) {
      if (!effect || !effect->baseEffect) continue;

      // L3 (v0.7.21): Track first valid effect during main loop (eliminates fallback loop)
      if (!firstValidEffect) {
        firstValidEffect = effect;
      }

      // Calculate effect cost using Skyrim's actual formula (v0.7.10)
      // Formula: baseCost × (magnitude^1.1) × durationFactor × areaFactor
      float baseCost = effect->baseEffect->data.baseCost;
      float magnitude = effect->effectItem.magnitude;
      float duration = static_cast<float>(effect->effectItem.duration);
      float area = static_cast<float>(effect->effectItem.area);

      // Duration factor: 1 for instant, scales with duration otherwise
      float durationFactor = (duration > 0) ? (duration / 10.0f) : 1.0f;

      // Area factor: 1 for single-target, 0.15 × area for AoE spells
      float areaFactor = (area > 0) ? (0.15f * area) : 1.0f;

      // Magnitude uses exponential scaling (1.1 exponent)
      float magnitudeFactor = std::pow(std::max(1.0f, magnitude), 1.1f);

      float cost = baseCost * magnitudeFactor * durationFactor * areaFactor;

      if (cost > highestCost) {
        highestCost = cost;
        costliestEffect = effect;
      }
      }

      // Return costliest if found, otherwise first valid effect (safety fallback)
      return costliestEffect ? costliestEffect : firstValidEffect;
   }

   MagicSchool SpellClassifier::DetermineMagicSchool(RE::Effect* costliestEffect) const
   {
      // OPTIMIZATION (v0.7.19): costliestEffect is pre-computed by caller
      if (!costliestEffect || !costliestEffect->baseEffect) {
      return MagicSchool::Unknown;
      }

      // Use SKSE API: GetMagickSkill() returns the ActorValue for the spell's school
      auto skillAV = costliestEffect->baseEffect->GetMagickSkill();

      switch (skillAV) {
      case RE::ActorValue::kDestruction:  return MagicSchool::Destruction;
      case RE::ActorValue::kRestoration:  return MagicSchool::Restoration;
      case RE::ActorValue::kAlteration:   return MagicSchool::Alteration;
      case RE::ActorValue::kIllusion:     return MagicSchool::Illusion;
      case RE::ActorValue::kConjuration:  return MagicSchool::Conjuration;
      default:                            return MagicSchool::Unknown;
      }
   }
}
