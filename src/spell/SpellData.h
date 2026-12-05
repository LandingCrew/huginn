#pragma once

namespace Huginn::Spell
{
   // Magic school classification (from GetMagickSkill() API)
   // Used for school-specific recommendations and perk interactions
   enum class MagicSchool : uint8_t
   {
      Unknown = 0,
      Destruction,
      Restoration,
      Alteration,
      Illusion,
      Conjuration
   };

   inline std::string_view MagicSchoolToString(MagicSchool school)
   {
      switch (school) {
      case MagicSchool::Destruction:  return "Destruction";
      case MagicSchool::Restoration:  return "Restoration";
      case MagicSchool::Alteration:   return "Alteration";
      case MagicSchool::Illusion:     return "Illusion";
      case MagicSchool::Conjuration:  return "Conjuration";
      default:                        return "Unknown";
      }
   }

   // Spell metadata: what the live engine reads of a spell (its name, school,
   // cost, casting and range). 0.24.57: the old classifier's judgements --
   // SpellType, SpellTag / SpellTagExt, ElementType, TypeEvidence -- fed only
   // the old engine (D2) and retired with it; what an effect does is the
   // effect catalog's (cap(i), core/CapFacets.h).
   struct SpellData
   {
      RE::FormID formID;           // Unique spell form ID
      std::string name;            // Spell name for display
      MagicSchool school;          // Magic school (v0.7.1)
      uint32_t baseCost;           // Magicka cost (unmodified by perks)
      bool isConcentration;        // Continuous vs one-shot
      float range;                 // Max effective range (0 = self/touch)
      bool isFavorited = false;    // Is in favorites menu (v0.7.8)

      // String representation for logging
      [[nodiscard]] std::string ToString() const
      {
      return std::format(
        "SpellData[id={:08X}, name='{}', school={}, cost={}, concentration={}, range={}, fav={}]",
        formID,
        name,
        MagicSchoolToString(school),
        baseCost,
        isConcentration,
        range,
        isFavorited);
      }

      // Equality operator
      bool operator==(const SpellData&) const = default;
   };
}
