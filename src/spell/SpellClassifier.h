#pragma once

#include "SpellData.h"

namespace Huginn::Spell
{
   // SpellClassifier reads what the live engine needs of a spell from the game:
   // its name, school, base cost, casting type and range (SpellData). 0.24.57:
   // its judgements of what a spell is FOR -- the type, tags and element, and
   // the Huginn_Overrides.ini corrections to them -- fed only the old engine
   // (D2) and retired with it; the effect catalog answers that now (cap(i),
   // core/CapFacets.h). The name is kept (no rename while the engine settles).
   class SpellClassifier
   {
   public:
      SpellClassifier() = default;
      ~SpellClassifier() = default;

      // Read a spell from its SKSE spell object
      [[nodiscard]] SpellData ClassifySpell(RE::SpellItem* spell) const;

      // OPTIMIZATION (v0.7.20 H1+H6): Made public for delegation from ScrollClassifier
      // Get the effect with the highest magicka cost (primary/defining effect)
      // Uses Skyrim's actual cost formula: baseCost x magnitude^1.1 x durationFactor x areaFactor
      [[nodiscard]] RE::Effect* GetCostliestEffect(RE::SpellItem* spell) const;

   private:
      [[nodiscard]] MagicSchool DetermineMagicSchool(RE::Effect* costliestEffect) const;
      [[nodiscard]] uint32_t GetBaseCost(RE::SpellItem* spell) const;
      [[nodiscard]] bool IsConcentration(RE::SpellItem* spell) const;
      [[nodiscard]] float GetEffectiveRange(RE::SpellItem* spell, RE::EffectSetting* primaryEffect) const;
   };
}
