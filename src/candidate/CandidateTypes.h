#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <RE/Skyrim.h>

#include "spell/SpellData.h"
#include "learning/item/ItemData.h"
#include "learning/item/ItemRegistry.h"    // For InventoryItem
#include "weapon/WeaponData.h"
#include "scroll/ScrollData.h"
#include "scroll/ScrollRegistry.h" // For InventoryScroll
#include "apparel/ApparelData.h"        // #65: craft-relevant wearables
#include "context/ContextReason.h" // Context::ContextReason (override reason)

namespace Huginn::Candidate
{
    // =============================================================================
    // SOURCE TYPE - Identifies which registry/system the candidate came from
    // =============================================================================
    // Mapping to CandidateVariant types:
    //   Spell   -> SpellCandidate
    //   Potion  -> ItemCandidate   (sourceType distinguishes from Food/SoulGem)
    //   Scroll  -> ScrollCandidate
    //   Weapon  -> WeaponCandidate
    //   Ammo    -> AmmoCandidate
    //   SoulGem -> ItemCandidate   (sourceType = SoulGem)
    //   Food    -> ItemCandidate   (sourceType = Food)
    //   Staff   -> WeaponCandidate (sourceType = Staff)
    //   Apparel -> ApparelCandidate
    // =============================================================================
    enum class SourceType : uint8_t
    {
        Spell = 0,
        Potion = 1,
        Scroll = 2,
        Weapon = 3,
        Ammo = 4,
        SoulGem = 5,
        Food = 6,
        Staff = 7,
        Apparel = 8,   // #65: fortify-crafting gear (workstation contexts only)
        Torch = 9,     // Carried light sources (darkness context only)
        _Count       // Sentinel for array sizing - must be last
    };

    /// Number of valid source types (excludes _Count sentinel)
    inline constexpr size_t SOURCE_TYPE_COUNT = static_cast<size_t>(SourceType::_Count);

    // =============================================================================
    // CANDIDATE BASE - Common fields shared by all candidate types
    // =============================================================================
    struct CandidateBase
    {
        RE::FormID formID = 0;
        uint16_t uniqueID = 0;       // ExtraUniqueID for Wheeler (weapons/armor only)
        SourceType sourceType = SourceType::Spell;
        std::string_view name;

        // Already equipped (set by the gather; the filter visitor drops an
        // equipped torch or ammo as Reason::equipped)
        bool isEquipped = false;

        // Why an OVERRIDE surfaced this candidate (set by OverrideManager only —
        // ordinary candidates leave it None and the display falls back to the
        // per-tick context reason). See Context::ContextReason.
        // NOTE: baseRelevance field removed in v0.12.x (R8.3: ranked on the choice score)
        Context::ContextReason overrideReason = Context::ContextReason::None;

        // Deduplication key combines source type, unique ID, and form ID.
        // Layout: [sourceType:8][uniqueID:16][formID:32] (bits 48-55, 32-47, 0-31)
        // uniqueID distinguishes enchanted weapon instances sharing the same base formID.
        // For non-weapon candidates uniqueID is 0, so the key still deduplicates correctly.
        [[nodiscard]] constexpr uint64_t GetDeduplicationKey() const noexcept {
            return (static_cast<uint64_t>(sourceType) << 48) |
                   (static_cast<uint64_t>(uniqueID) << 32) |
                   static_cast<uint64_t>(formID);
        }
    };

    // =============================================================================
    // SPELL CANDIDATE - Wraps SpellData with candidate metadata
    // =============================================================================
    struct SpellCandidate : CandidateBase
    {
        Spell::SpellType type = Spell::SpellType::Unknown;
        Spell::SpellTag tags = Spell::SpellTag::None;
        Spell::SpellTagExt tagsExt = Spell::SpellTagExt::None;  // #79: the four that didn't fit in 32 bits
        Spell::MagicSchool school = Spell::MagicSchool::Unknown;
        Spell::ElementType element = Spell::ElementType::None;
        uint32_t baseCost = 0;
        float effectiveCost = 0.0f;  // Perk/enchant-adjusted cost, cached during gathering
        bool isConcentration = false;
        float range = 0.0f;
        bool isFavorited = false;

        SpellCandidate() { sourceType = SourceType::Spell; }

        // Factory: Create SpellCandidate from SpellData
        [[nodiscard]] static SpellCandidate FromSpellData(const Spell::SpellData& data);
    };

    // =============================================================================
    // ITEM CANDIDATE - Wraps ItemData for potions, food, soul gems
    // =============================================================================
    struct ItemCandidate : CandidateBase
    {
        Item::ItemType type = Item::ItemType::Unknown;
        Item::ItemTag tags = Item::ItemTag::None;
        Item::ItemTagExt tagsExt = Item::ItemTagExt::None;  // v0.8: Extended tags (Lingering, etc.)
        Item::MagicSchool school = Item::MagicSchool::None;        // Which magic school (for FortifyMagicSchool)
        Item::CombatSkill combatSkill = Item::CombatSkill::None;   // Which combat skill (for FortifyCombatSkill)
        Item::UtilitySkill utilitySkill = Item::UtilitySkill::None; // Which utility skill (for FortifyUtilitySkill)
        float magnitude = 0.0f;   // Effect strength (e.g., restore 50 health)
        float duration = 0.0f;    // Effect duration in seconds
        uint32_t value = 0;       // Gold value: the potency proxy when magnitude and duration are both 0
        int32_t count = 0;        // Inventory count

        ItemCandidate() { sourceType = SourceType::Potion; }

        // Factory: Create ItemCandidate from ItemData + inventory count
        [[nodiscard]] static ItemCandidate FromItemData(const Item::ItemData& data, int32_t inventoryCount);

        // Factory: Create ItemCandidate from InventoryItem
        [[nodiscard]] static ItemCandidate FromInventoryItem(const Item::InventoryItem& invItem);
    };

    // =============================================================================
    // WEAPON CANDIDATE - Wraps WeaponData for favorited/relevant weapons
    // =============================================================================
    struct WeaponCandidate : CandidateBase
    {
        Weapon::WeaponType type = Weapon::WeaponType::Unknown;
        Weapon::WeaponTag tags = Weapon::WeaponTag::None;
        // Effective damage for THIS inventory stack: the base form's number
        // with its tempering multiplied in. Not the base form's damage, which
        // is the same for a pristine Iron Sword and a Legendary one.
        float damage = 0.0f;

        // Attack-speed multiplier off the base form. Carried only so the
        // ranking tie-break can talk about DPS rather than raw damage; nothing
        // else reads it. See ScoredCandidate::TieBreakDps().
        float speed = 1.0f;
        float currentCharge = 0.0f;  // fraction 0-1: charge / capacity (WeaponRegistry divides)
        float maxCharge = 0.0f;      // capacity, in charge points
        bool hasEnchantment = false;
        bool isFavorited = false;

        WeaponCandidate() { sourceType = SourceType::Weapon; }

        // Factory: Create WeaponCandidate from WeaponData
        [[nodiscard]] static WeaponCandidate FromWeaponData(const Weapon::WeaponData& data, bool favorited);

        // Factory: Create WeaponCandidate from InventoryWeapon
        [[nodiscard]] static WeaponCandidate FromInventoryWeapon(const Weapon::InventoryWeapon& invWeapon);

        // Helper: the charge as a fraction (0.0-1.0); 1 without a capacity.
        // currentCharge is already charge / capacity: dividing by maxCharge
        // again read a charged weapon as ~0% (the widget showed 0% on a full
        // staff; D2's prior read every enchanted weapon as low; 0.24.54).
        // A NaN charge reads 0: the range is tested positively, so NaN fails
        // it (the widget casts the result to int).
        [[nodiscard]] float GetChargePercent() const noexcept {
            if (!(maxCharge > 0.0f)) return 1.0f;
            if (!(currentCharge >= 0.0f)) return 0.0f;
            return currentCharge > 1.0f ? 1.0f : currentCharge;
        }
    };

    // =============================================================================
    // AMMO CANDIDATE - Wraps AmmoData for arrows/bolts
    // =============================================================================
    struct AmmoCandidate : CandidateBase
    {
        Weapon::AmmoType type = Weapon::AmmoType::Unknown;
        Weapon::WeaponTag tags = Weapon::WeaponTag::None;
        float baseDamage = 0.0f;
        bool hasEnchantment = false;
        int32_t count = 0;

        AmmoCandidate() { sourceType = SourceType::Ammo; }

        // Factory: Create AmmoCandidate from AmmoData + count
        [[nodiscard]] static AmmoCandidate FromAmmoData(const Weapon::AmmoData& data, int32_t inventoryCount);

        // Factory: Create AmmoCandidate from InventoryAmmo
        [[nodiscard]] static AmmoCandidate FromInventoryAmmo(const Weapon::InventoryAmmo& invAmmo);
    };

    // =============================================================================
    // SCROLL CANDIDATE - Wraps ScrollData for spell scrolls
    // =============================================================================
    struct ScrollCandidate : CandidateBase
    {
        Scroll::ScrollType type = Scroll::ScrollType::Unknown;
        Scroll::ScrollTag tags = Scroll::ScrollTag::None;
        Scroll::ScrollTagExt tagsExt = Scroll::ScrollTagExt::None;  // #79
        Scroll::MagicSchool school = Scroll::MagicSchool::Unknown;
        Scroll::ElementType element = Scroll::ElementType::None;
        float magnitude = 0.0f;
        float duration = 0.0f;
        int32_t count = 0;

        ScrollCandidate() { sourceType = SourceType::Scroll; }

        // Factory: Create ScrollCandidate from ScrollData + count
        [[nodiscard]] static ScrollCandidate FromScrollData(const Scroll::ScrollData& data, int32_t inventoryCount);

        // Factory: Create ScrollCandidate from InventoryScroll
        [[nodiscard]] static ScrollCandidate FromInventoryScroll(const Scroll::InventoryScroll& invScroll);
    };

    // =============================================================================
    // APPAREL CANDIDATE - Wraps ApparelData for fortify-crafting gear (#65)
    // =============================================================================
    // Unlike every other candidate this one is EQUIPPED AND LEFT ON rather than
    // used up: there is no cooldown (see CandidateGenerator) and no consumption
    // event, so `isEquipped` is what keeps a piece you are already wearing out of
    // the pool. It is also the only source with no baseline context weight — a
    // Fortify Smithing ring is relevant at a forge and nowhere else, so
    // the legacy context weight is 0 away from a workstation instead of falling
    // back to baseRelevanceWeight.
    // =============================================================================
    struct ApparelCandidate : CandidateBase
    {
        Apparel::CraftSkill  craftSkill = Apparel::CraftSkill::None;  // Strongest craft
        float                magnitude = 0.0f;  // ...and its magnitude — the ranking key
        // Every craft this piece fortifies. The context weight reads this rather
        // than craftSkill: a "Fortify Alchemy 5 / Fortify Smithing 20" ring has a
        // Smithing primary but must still surface at an alchemy lab.
        Apparel::CraftMagnitudes magnitudes;
        // No `slot` here on purpose. ApparelData carries one for its ToString(),
        // which the registry logs; nothing outside that reads an ApparelSlot, and
        // a field on the candidate with no consumer is the exact dead weight the
        // roadmap's "three tag values have no writer" entry is about.

        ApparelCandidate() { sourceType = SourceType::Apparel; }

        // Factory: Create ApparelCandidate from InventoryApparel
        [[nodiscard]] static ApparelCandidate FromInventoryApparel(
            const Apparel::InventoryApparel& invApparel);
    };

    // =============================================================================
    // TORCH CANDIDATE - a carried light source (TESObjectLIGH with kCanCarry)
    // =============================================================================
    // The non-caster's answer to darkness. Like apparel it has NO baseline
    // context weight -- it draws darknessWeight and nothing else, so it never
    // reaches the bar in daylight -- and it is equipped and left on rather than
    // used up, so `isEquipped` (a torch already in hand) keeps it out of the
    // pool. Always goes to the LEFT hand (EquipManager::EquipTorch).
    // =============================================================================
    struct TorchCandidate : CandidateBase
    {
        int32_t count = 0;

        TorchCandidate() { sourceType = SourceType::Torch; }
    };

    // =============================================================================
    // CANDIDATE VARIANT - Unified type for polymorphic candidate handling
    // Using std::variant avoids virtual dispatch overhead
    // =============================================================================
    using CandidateVariant = std::variant<
        SpellCandidate,
        ItemCandidate,
        WeaponCandidate,
        AmmoCandidate,
        ScrollCandidate,
        ApparelCandidate,
        TorchCandidate
    >;

    // Helper for compile-time exhaustiveness checks in CandidateVariant visitors:
    // `else { static_assert(always_false_v<T>, ...); }` turns a forgotten case for
    // a newly-added variant alternative into a build error instead of a silent,
    // visitor-specific fallback value.
    template <class>
    inline constexpr bool always_false_v = false;

    // Helper: Get reference to CandidateBase from variant (const version)
    [[nodiscard]] inline const CandidateBase& GetBase(const CandidateVariant& v) noexcept {
        return std::visit([](const auto& c) -> const CandidateBase& { return c; }, v);
    }

    // Helper: Get reference to CandidateBase from variant (mutable version)
    [[nodiscard]] inline CandidateBase& GetBase(CandidateVariant& v) noexcept {
        return std::visit([](auto& c) -> CandidateBase& { return c; }, v);
    }

    // Helper: Get FormID from variant
    [[nodiscard]] inline RE::FormID GetFormID(const CandidateVariant& v) noexcept {
        return GetBase(v).formID;
    }

    // Helper: Get UniqueID from variant (non-zero for weapons/armor)
    [[nodiscard]] inline uint16_t GetUniqueID(const CandidateVariant& v) noexcept {
        return GetBase(v).uniqueID;
    }

    // Helper: Is this item identified per INSTANCE (ExtraUniqueID) rather than
    // by its form? Weapons (staves included) and apparel -- the TESObjectWEAP
    // and TESObjectARMO candidates, which is exactly the set
    // Wheeler::WheelSync::RequiresUniqueID refuses with uniqueID 0. Everything
    // else is the form alone.
    [[nodiscard]] inline bool IsInstanceItem(const CandidateVariant& v) noexcept {
        return std::holds_alternative<WeaponCandidate>(v) || std::holds_alternative<ApparelCandidate>(v);
    }

    // Helper: Get SourceType from variant
    [[nodiscard]] inline SourceType GetSourceType(const CandidateVariant& v) noexcept {
        return GetBase(v).sourceType;
    }

    // Helper: Get name from variant
    [[nodiscard]] inline std::string_view GetName(const CandidateVariant& v) noexcept {
        return GetBase(v).name;
    }

    // Helper: Check if candidate is favorited. Single source of truth -- used by
    // ScoredCandidate::IsFavorited, the favorite_suppressed filter (R8.1,
    // CandidateFilters) and the scorer's favourites logic. A candidate type is
    // favourited when it carries an isFavorited flag (today spells and
    // weapons); a type that gains one is picked up by every caller at once.
    template <class T>
    [[nodiscard]] constexpr bool IsFavoritedCandidate(const T& c) noexcept {
        if constexpr (requires { c.isFavorited; }) {
            return c.isFavorited;
        } else {
            return false;  // Items, scrolls, ammo don't have favorites
        }
    }

    [[nodiscard]] inline bool IsFavorited(const CandidateVariant& v) noexcept {
        return std::visit([](const auto& c) -> bool { return IsFavoritedCandidate(c); }, v);
    }

    // NOTE: GetRelevance() helper removed in v0.12.x (R8.3: ranked on the choice score)

    // Helper: Check if variant is a specific type
    template<typename T>
    [[nodiscard]] inline bool IsType(const CandidateVariant& v) noexcept {
        return std::holds_alternative<T>(v);
    }

    // Helper: Get typed candidate (throws if wrong type)
    template<typename T>
    [[nodiscard]] inline const T& GetAs(const CandidateVariant& v) {
        return std::get<T>(v);
    }

    template<typename T>
    [[nodiscard]] inline T& GetAs(CandidateVariant& v) {
        return std::get<T>(v);
    }

    // Helper: Try to get typed candidate (returns nullptr if wrong type)
    template<typename T>
    [[nodiscard]] inline const T* TryGetAs(const CandidateVariant& v) noexcept {
        return std::get_if<T>(&v);
    }

    template<typename T>
    [[nodiscard]] inline T* TryGetAs(CandidateVariant& v) noexcept {
        return std::get_if<T>(&v);
    }

    // =============================================================================
    // SOURCE TYPE UTILITIES
    // =============================================================================
    [[nodiscard]] inline constexpr const char* SourceTypeToString(SourceType type) noexcept {
        switch (type) {
            case SourceType::Spell:   return "Spell";
            case SourceType::Potion:  return "Potion";
            case SourceType::Scroll:  return "Scroll";
            case SourceType::Weapon:  return "Weapon";
            case SourceType::Ammo:    return "Ammo";
            case SourceType::SoulGem: return "SoulGem";
            case SourceType::Food:    return "Food";
            case SourceType::Staff:   return "Staff";
            case SourceType::Apparel: return "Apparel";
            case SourceType::Torch:   return "Torch";
            default:                  return "Unknown";
        }
    }

    // =============================================================================
    // STATIC ASSERTIONS - Compile-time verification
    // =============================================================================
    static_assert(SOURCE_TYPE_COUNT == 10, "SOURCE_TYPE_COUNT must match number of SourceType values");
    // CandidateBase::name is a string_view borrowing from persistent registry data.
    static_assert(sizeof(CandidateBase) <= 56, "CandidateBase struct size check");

}  // namespace Huginn::Candidate
