#pragma once

#include <algorithm>

namespace Huginn::Item
{
   // What a restore effect gives back within `windowSec` seconds: the whole
   // magnitude once for an instant potion (duration 0), magnitude-per-second
   // times the time inside the window for a heal-over-time one. See
   //
   // Magnitude alone cannot compare potions across load orders: a vanilla
   // or Apothecary restore is instant (dur 0, magnitude = the whole heal),
   // a Requiem/LoreRim one heals over time (magnitude = per second). So an
   // instant potion counts its magnitude once, and a heal-over-time one
   // counts what it restores inside the window. LoreRim Restore Health
   // (Fair), 8/s for 20 s, is 40 within 5 s; a vanilla 50-point instant
   // potion is 50.
   [[nodiscard]] inline float RestoredWithin(float magnitude, float duration, float windowSec) noexcept
   {
      return magnitude * std::clamp(duration, 1.0f, std::max(windowSec, 1.0f));
   }

   // =============================================================================
   // ITEM TYPE (Primary classification)
   // =============================================================================

   // What the game says an alchemy item or soul gem is: the candidate's
   // source (potion, food or soul gem: CandidateTypes FromItemData) and the
   // soul gem split read it. 0.24.57: the old classifier's tags, element and
   // fortify skill fields fed only the old engine (D2) and retired with it;
   // what an effect does is the effect catalog's (cap(i), core/CapFacets.h).
   enum class ItemType : uint8_t
   {
      Unknown = 0,
      HealthPotion,     // Restore health
      MagickaPotion,    // Restore magicka
      StaminaPotion,    // Restore stamina
      ResistPotion,     // Resist fire/frost/shock/poison/magic
      BuffPotion,       // Fortify attribute/skill
      CurePotion,       // Cure disease/poison
      Poison,           // Hostile (apply to weapon)
      Food,             // CC Survival Mode food
      Alcohol,          // Alcoholic beverages (ale, mead, wine, skooma)
      SoulGem           // Soul gem for weapon recharge
   };

   // =============================================================================
   // STRING CONVERSIONS (for logging)
   // =============================================================================

   inline std::string_view ItemTypeToString(ItemType type)
   {
      switch (type) {
      case ItemType::HealthPotion:   return "HealthPotion";
      case ItemType::MagickaPotion:  return "MagickaPotion";
      case ItemType::StaminaPotion:  return "StaminaPotion";
      case ItemType::ResistPotion:   return "ResistPotion";
      case ItemType::BuffPotion:     return "BuffPotion";
      case ItemType::CurePotion:     return "CurePotion";
      case ItemType::Poison:         return "Poison";
      case ItemType::Food:           return "Food";
      case ItemType::Alcohol:        return "Alcohol";
      case ItemType::SoulGem:        return "SoulGem";
      default:                       return "Unknown";
      }
   }

   // =============================================================================
   // ITEM DATA STRUCT
   // =============================================================================
   // Item metadata: what the registry and the candidates read of an item.
   // =============================================================================

   struct ItemData
   {
      RE::FormID formID = 0;              // Unique item form ID
      std::string name;                   // Item name for display
      ItemType type = ItemType::Unknown;  // Primary type classification

      // Effect specifics
      // Effect magnitude (for potency comparison). For SOUL GEMS this is the
      // SOUL_LEVEL currently held (0 = empty), not the gem's capacity — what
      // comes back as charge, not how big the gem is.
      float magnitude = 0.0f;
      float duration = 0.0f;              // Effect duration (seconds; 0 = instant)
      uint32_t value = 0;                 // Gold value
      bool isHostile = false;             // Poison vs beneficial

      // Soul gem fill state (v0.10.0)
      bool isFilled = false;  // True if soul gem contains a soul (for weapon recharge)
      // How many instances in the stack are filled — NOT the stack size. Ten
      // petty gems with one soul among them is a registry count of 10 and a
      // filledCount of 1, and only the 1 can recharge anything. The candidate
      // path carries this as its count so the scarcity penalty sees the gems
      // that can actually be spent.
      int32_t filledCount = 0;

      // =======================================================================
      // HELPER METHODS
      // =======================================================================

      // R11: the harmful-side-effect test by tags is gone; the override
      // finders ask the effect catalog's self_harm, intoxication and hostile facets
      // (core/CapFacets.h HasSideEffect).

      // String representation for logging
      [[nodiscard]] std::string ToString() const
      {
      std::string extras;
      if (type == ItemType::SoulGem) {
        extras += std::format(" filled={}", isFilled);
      }

      return std::format(
        "ItemData[id={:08X}, name='{}', type={}, "
        "magnitude={:.1f}, duration={:.1f}, value={}, hostile={}{}]",
        formID,
        name,
        ItemTypeToString(type),
        magnitude,
        duration,
        value,
        isHostile,
        extras);
      }

      // Equality operator
      bool operator==(const ItemData&) const = default;
   };
}
