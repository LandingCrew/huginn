#pragma once

#include "../spell/SpellData.h"  // Reuse MagicSchool

namespace Huginn::Scroll
{
   // =============================================================================
   // SCROLL DATA (v0.7.7)
   // =============================================================================
   // Scroll metadata: what the live engine reads of a scroll. Scrolls are
   // consumable spell casts - they are read by the spell reader. A scroll is
   // essentially a one-time spell with no magicka cost. 0.24.57: the type,
   // tags and element the spell classifier judged fed only the old engine
   // (D2) and retired with it.
   // =============================================================================

   using MagicSchool = Spell::MagicSchool;   // Destruction, Restoration, Alteration, Illusion, Conjuration

   struct ScrollData
   {
      RE::FormID formID = 0;                     // Unique scroll form ID
      std::string name;                          // Scroll name for display
      MagicSchool school = MagicSchool::Unknown; // Magic school

      // Scroll-specific properties
      float magnitude = 0.0f;                    // Effect magnitude (for potency comparison)
      float duration = 0.0f;                     // Effect duration in seconds
      uint32_t baseCost = 0;                     // Base magicka cost of the scroll's spell effects (for comparison)

      // String representation for logging
      [[nodiscard]] std::string ToString() const
      {
      return std::format(
        "ScrollData[id={:08X}, name='{}', school={}, magnitude={:.1f}, duration={:.1f}, cost={}]",
        formID,
        name,
        Spell::MagicSchoolToString(school),
        magnitude,
        duration,
        baseCost);
      }

      // Equality operator
      bool operator==(const ScrollData&) const = default;
   };

   // =============================================================================
   // INVENTORY WRAPPER (v0.7.7)
   // =============================================================================
   // Track scrolls in the player's inventory.
   // Unlike potions (alchemy items) but like weapons, scrolls can be of the same
   // type but with different counts. We track count changes for consumption detection.
   // =============================================================================

   struct InventoryScroll
   {
      ScrollData data;                           // Classification data
      int32_t count = 0;                         // Current inventory count
      int32_t previousCount = 0;                 // Count at last full reconciliation (for delta detection)

      [[nodiscard]] std::string ToString() const
      {
      return std::format(
        "InventoryScroll[{}, count={}, prev={}]",
        data.name,
        count,
        previousCount);
      }
   };
}
