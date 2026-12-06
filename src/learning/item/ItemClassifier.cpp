#include "ItemClassifier.h"
#include "util/NameMatch.h"

namespace Huginn::Item
{
   namespace
   {
      bool IsResistAV(RE::ActorValue av) noexcept
      {
      switch (av) {
      case RE::ActorValue::kResistFire:
      case RE::ActorValue::kResistFrost:
      case RE::ActorValue::kResistShock:
      case RE::ActorValue::kPoisonResist:
      case RE::ActorValue::kResistMagic:
      case RE::ActorValue::kResistDisease:
        return true;
      default:
        return false;
      }
      }
   }

   ItemData ItemClassifier::ClassifyItem(RE::AlchemyItem* item) const
   {
      if (!item) {
      // E6 (v0.7.21): Standardized to warn - null input is caller error, not system error
      logger::warn("ClassifyItem called with null item"sv);
      return ItemData{};
      }

      ItemData data{};
      data.formID = item->GetFormID();
      data.name = item->GetName();
      data.value = item->GetGoldValue();
      data.isHostile = item->IsPoison();

      // The type: the game's own flags and the primary effect first
      // (DetermineItemType). It routes the candidate's source (potion, food or
      // soul gem) and the soul gem split; nothing else reads it since the old
      // engine retired (0.24.57).
      {
      data.type = DetermineItemType(item);  // API-based
      // Neither food, poison nor medicine to the game: survival food by its
      // effects. Until 0.24.57 the old classifier's tags decided this tail;
      // its hunger and warmth tests are kept here, without the tags, and so
      // is its order: a cure, restore, resist or hostile effect came first.
      if (data.type == ItemType::Unknown && HasSurvivalFoodEffect(item) &&
          !HasPotionFirstEffect(item, data.name)) {
        data.type = ItemType::Food;
      }
      // Last resort: a potion the game itself marks beneficial but whose
      // effect no rule knows -- Apothecary's Potion of the Defender (armor
      // rating, AV 39) and Potion of the Barbarian (power attacks, AV 114).
      if (data.type == ItemType::Unknown && !item->IsPoison()) {
        const bool beneficial = std::any_of(item->effects.begin(), item->effects.end(),
          [](const auto* effect) {
             return effect && effect->baseEffect && !effect->baseEffect->IsHostile() &&
                    HasKeyword(effect->baseEffect, "MagicAlchBeneficial");
          });
        if (beneficial) {
          data.type = ItemType::BuffPotion;
        }
      }
      // Sub-classify food items: check if actually alcohol
      if (data.type == ItemType::Food && IsAlcohol(item, data.name)) {
        data.type = ItemType::Alcohol;
      }
      }

      // STEP 3: Get magnitude and duration from costliest effect
      data.magnitude = GetPrimaryMagnitude(item);
      data.duration = GetPrimaryDuration(item);

      // STEP 4: Soul gem capacity encoding (v0.7.8)
      //
      // FALLBACK PATH ONLY — reached by mod items that are AlchemyItem forms
      // wearing soul gem keywords, never by a real TESSoulGem (ClassifySoulGem
      // handles those and reads the soul actually held). There is no soul data
      // to read here at all, so capacity stands in for it: a rough proxy, and
      // the best available. (The capacity bits among the old tags retired
      // with the old engine, 0.24.57: only the registry's soul-gem views read
      // them.)
      //
      // Black is 5, not 6: SOUL_LEVEL tops out at kGrand=5, so a 6 would rank
      // these fallback items above anything the real API can produce.
      if (data.type == ItemType::SoulGem) {
      auto* keywordForm = item->As<RE::BGSKeywordForm>();
      if      (HasKeyword(keywordForm, "SoulGemBlack"))   data.magnitude = 5.0f;
      else if (HasKeyword(keywordForm, "SoulGemGrand"))   data.magnitude = 5.0f;
      else if (HasKeyword(keywordForm, "SoulGemGreater")) data.magnitude = 4.0f;
      else if (HasKeyword(keywordForm, "SoulGemCommon"))  data.magnitude = 3.0f;
      else if (HasKeyword(keywordForm, "SoulGemLesser"))  data.magnitude = 2.0f;
      else if (HasKeyword(keywordForm, "SoulGemPetty"))   data.magnitude = 1.0f;
      else data.magnitude = 0.0f;  // Unknown soul gem
      }

      return data;
   }

   ItemData ItemClassifier::ClassifySoulGem(RE::TESSoulGem* soulGem) noexcept
   {
      if (!soulGem) {
      logger::warn("ItemClassifier::ClassifySoulGem called with nullptr"sv);
      return ItemData{};
      }

      ItemData data{};
      data.formID = soulGem->GetFormID();
      data.name = soulGem->GetName();
      data.type = ItemType::SoulGem;
      data.value = soulGem->GetGoldValue();
      data.isHostile = false;
      data.duration = 0.0f;

      // Magnitude is the soul the gem HOLDS, not the size of the gem.
      //
      // It used to be GetMaximumCapacity(), which ranked a Grand gem holding a
      // petty soul above a Common gem holding a common one — less charge
      // returned, and the expensive gem spent to do it. Capacity is the box;
      // this is what is in it, and only this decides the recharge.
      //
      // SOUL_LEVEL runs kNone=0 … kGrand=5. There is no 6 — the old comment
      // claiming 1-6 came from the keyword table's SoulGemBlack=6, a value the
      // API cannot return.
      //
      // Base form only, so this sees vendor/loot gems that ship with a soul.
      // Player-filled gems keep theirs in ExtraSoul, which is per-instance and
      // invisible here — ItemRegistry's scan reads that and overrides.
      data.magnitude = static_cast<float>(soulGem->GetContainedSoul());

      logger::trace("Classified soul gem: {} (soul={:.0f}, capacity={})"sv,
      data.name, data.magnitude, static_cast<int>(soulGem->GetMaximumCapacity()));

      return data;
   }

   ItemType ItemClassifier::DetermineItemType(RE::AlchemyItem* item) noexcept
   {
      // TIER 0: Soul gem detection (HIGHEST PRIORITY - v0.7.8)
      // Soul gems are AlchemyItem but need special handling before other checks
      if (HasSoulGemKeyword(item)) {
      return ItemType::SoulGem;
      }

      // TIER 1: Built-in API classification (most reliable)
      if (item->IsPoison()) {
      return ItemType::Poison;
      }
      if (item->IsFood()) {
      return ItemType::Food;
      }

      // Not food, poison or medicine: Unknown, and the caller falls back to
      // the survival food tests (HasSurvivalFoodEffect).
      if (!item->IsMedicine()) {
      return ItemType::Unknown;
      }

      // TIER 2: Effect-based classification for medicines (potions)
      auto* effect = GetCostliestEffect(item);
      if (!effect || !effect->baseEffect) {
      return ItemType::BuffPotion;  // Default for medicine without effects
      }

      auto arch = effect->baseEffect->GetArchetype();
      auto primaryAV = effect->baseEffect->data.primaryAV;

      // Cure effects (check specific archetypes)
      if (arch == RE::EffectSetting::Archetype::kCureDisease ||
          arch == RE::EffectSetting::Archetype::kCurePoison) {
      return ItemType::CurePotion;
      }

      // Value modifiers (restore) - these RESTORE current value (healing potions)
      if (arch == RE::EffectSetting::Archetype::kValueModifier) {
      bool isHostile = effect->baseEffect->IsHostile();

      // ...unless its keyword says it fortifies the vital instead.
      const bool fortifies =
        ClassifyVitalEffect(effect->baseEffect, primaryAV) == VitalEffect::Fortify;
      if (!isHostile) {
        if (!fortifies) {
           switch (primaryAV) {
           case RE::ActorValue::kHealth:
            return ItemType::HealthPotion;
           case RE::ActorValue::kMagicka:
            return ItemType::MagickaPotion;
           case RE::ActorValue::kStamina:
            return ItemType::StaminaPotion;
           default:
            break;
           }
        }

        // Resist potions: the resistance is either what the effect modifies
        // (primaryAV) or what it is resisted by (resistVariable)
        if (IsResistAV(primaryAV)) {
           return ItemType::ResistPotion;
        }
        auto resistAV = effect->baseEffect->data.resistVariable;
        if (resistAV != RE::ActorValue::kNone) {
           switch (resistAV) {
           case RE::ActorValue::kResistFire:
           case RE::ActorValue::kResistFrost:
           case RE::ActorValue::kResistShock:
           case RE::ActorValue::kPoisonResist:
           case RE::ActorValue::kResistMagic:
           case RE::ActorValue::kResistDisease:
            return ItemType::ResistPotion;
           default:
            break;
           }
        }
      }
      }

      // Peak value modifiers (fortify) - these MODIFY max value (buff potions)
      // Fortify Health/Magicka/Stamina increase the max, not current value
      if (arch == RE::EffectSetting::Archetype::kPeakValueModifier) {
      bool isHostile = effect->baseEffect->IsHostile();
      if (!isHostile) {
        // A Peak modifier on a resistance IS a resist potion (Apothecary)
        if (IsResistAV(primaryAV)) {
           return ItemType::ResistPotion;
        }
        // ...and one whose keyword says it restores a vital is a heal
        // (LoreRim builds its restores as Peak modifiers)
        if (ClassifyVitalEffect(effect->baseEffect, primaryAV) == VitalEffect::Restore) {
           switch (primaryAV) {
           case RE::ActorValue::kHealth:  return ItemType::HealthPotion;
           case RE::ActorValue::kMagicka: return ItemType::MagickaPotion;
           case RE::ActorValue::kStamina: return ItemType::StaminaPotion;
           default: break;
           }
        }
        // Fortify vitals are buffs, not restore potions
        return ItemType::BuffPotion;
      }
      }

      // Dual value modifiers (fortify + regenerate, or restore + regen for mods like LORERIM)
      if (arch == RE::EffectSetting::Archetype::kDualValueModifier) {
      bool isHostile = effect->baseEffect->IsHostile();
      if (!isHostile) {
        // Check if primary effect is restore vital (LORERIM uses DualValueModifier for restore potions)
        switch (primaryAV) {
        case RE::ActorValue::kHealth:
           return ItemType::HealthPotion;
        case RE::ActorValue::kMagicka:
           return ItemType::MagickaPotion;
        case RE::ActorValue::kStamina:
           return ItemType::StaminaPotion;
        default:
           break;
        }
      }
      // Fallback: fortify effects (non-vital primary AV)
      return ItemType::BuffPotion;
      }

      // Invisibility potion
      if (arch == RE::EffectSetting::Archetype::kInvisibility) {
      return ItemType::BuffPotion;
      }

      // Default: treat as buff potion (fortify effects, etc.)
      return ItemType::BuffPotion;
   }

   namespace
   {
      // Update.esm survival food effects, resolved once. Zero when Update.esm
      // lacks them (pre-AE-content runtimes), which simply matches nothing.
      struct SurvivalFoodEffects
      {
         RE::FormID hunger[4]{};
         RE::FormID restoreCold = 0;
         RE::FormID fortifyWarmth = 0;
      };

      const SurvivalFoodEffects& GetSurvivalFoodEffects()
      {
         static const SurvivalFoodEffects effects = [] {
            SurvivalFoodEffects e;
            auto* dh = RE::TESDataHandler::GetSingleton();
            if (!dh) return e;
            for (int i = 0; i < 4; ++i) {
               e.hunger[i] = dh->LookupFormID(0x2EE1 + i, "Update.esm"sv);
            }
            e.restoreCold = dh->LookupFormID(0x2EE5, "Update.esm"sv);
            e.fortifyWarmth = dh->LookupFormID(0x2EE6, "Update.esm"sv);
            logger::info("[ItemClassifier] Survival food effects: hunger {:08X}-{:08X}, cold {:08X}, warmth {:08X}"sv,
               e.hunger[0], e.hunger[3], e.restoreCold, e.fortifyWarmth);
            return e;
         }();
         return effects;
      }
   }


   bool ItemClassifier::IsSurvivalHungerEffect(const RE::EffectSetting* effect) noexcept
   {
      if (!effect) return false;
      const auto id = effect->GetFormID();
      for (const auto h : GetSurvivalFoodEffects().hunger) {
         if (h != 0 && id == h) return true;
      }
      return false;
   }

   bool ItemClassifier::IsSurvivalColdEffect(const RE::EffectSetting* effect) noexcept
   {
      if (!effect) return false;
      const auto id = effect->GetFormID();
      const auto& e = GetSurvivalFoodEffects();
      return (e.restoreCold != 0 && id == e.restoreCold) ||
             (e.fortifyWarmth != 0 && id == e.fortifyWarmth);
   }

   bool ItemClassifier::HasSurvivalFoodEffect(const RE::AlchemyItem* item) noexcept
   {
      // The hunger and warmth tests the old classifier's SatisfiesHunger /
      // SatisfiesCold tags were set by (retired 0.24.57), as one answer.
      if (!item) return false;
      for (auto* effect : item->effects) {
      if (!effect || !effect->baseEffect) continue;
      const auto* mgef = effect->baseEffect;
      // Vanilla CC Survival's food effects are fixed forms in Update.esm, and
      // the only reliable handle on them: Hunger 0x2EE1-0x2EE4, Restore Cold
      // 0x2EE5, Fortify Warmth 0x2EE6.
      if (IsSurvivalHungerEffect(mgef) || IsSurvivalColdEffect(mgef)) return true;
      // The effect's editor ID (with po3 Tweaks) or its display name (without)
      const std::string_view edid = mgef->GetFormEditorID();
      const char* full = mgef->GetFullName();
      const std::string_view effectName = full ? full : "";
      if (edid.find("RestoreHunger") != std::string_view::npos ||
          edid.find("RestoreCold") != std::string_view::npos ||
          edid.find("FoodWarm") != std::string_view::npos ||
          edid.find("FortifyWarmth") != std::string_view::npos) {
        return true;
      }
      if (!mgef->IsHostile() &&
          (Util::NameContainsWord(effectName, "hunger") || Util::NameContainsWord(effectName, "warmth") ||
           (Util::NameContainsWord(effectName, "restore") && Util::NameContainsWord(effectName, "cold")))) {
        return true;
      }
      // Survival food by effect keyword (LoreRim: CCSM_RestoreHunger*, ...)
      for (uint32_t k = 0; k < mgef->GetNumKeywords(); ++k) {
        auto kw = mgef->GetKeywordAt(k);
        if (!kw || !*kw) continue;
        const std::string_view kwid = (*kw)->GetFormEditorID();
        if (kwid.starts_with("CCSM_RestoreHunger") || kwid.starts_with("Survival_FoodRestoreHunger") ||
            kwid.starts_with("CCSM_RestoreCold") || kwid.starts_with("CCSM_FortifyWarmth") ||
            kwid.starts_with("Survival_MagicAlchFortifyWarmth") || kwid.starts_with("Survival_FoodWarm")) {
           return true;
        }
      }
      }
      // ...and by the item's own keywords (Survival Mode, SunHelm, Frostfall / CACO / OCF)
      const auto* keywordForm = item->As<RE::BGSKeywordForm>();
      for (const std::string_view kw : { "Survival_FoodRestoreHunger"sv, "Survival_FoodRestoreHungerSmall"sv,
                                         "Survival_FoodRestoreHungerMedium"sv, "Survival_FoodRestoreHungerLarge"sv,
                                         "_SH_LightFoodKeyword"sv, "_SH_MediumFoodKeyword"sv, "_SH_HeavyFoodKeyword"sv,
                                         "Survival_FoodWarm"sv, "Survival_FoodWarmSmall"sv, "Survival_FoodWarmMedium"sv,
                                         "Survival_FoodWarmLarge"sv, "FrostfallWarmFoodDrinkKeyword"sv, "_SH_SoupKeyword"sv }) {
      if (HasKeyword(keywordForm, kw)) return true;
      }
      return false;
   }

   bool ItemClassifier::HasPotionFirstEffect(const RE::AlchemyItem* item, std::string_view name) noexcept
   {
      // The retired tag order's precedence (0.24.57): cures, then a
      // vital restore without a fortify of the same vital, then resists, then
      // hostile effects, and only then the survival food tags. The tests are
      // the old effect scan's and its name fallback's.
      if (!item) return false;
      using Arch = RE::EffectSetting::Archetype;
      bool restores[3]{}, fortifies[3]{};
      for (auto* effect : item->effects) {
      if (!effect || !effect->baseEffect) continue;
      const auto* mgef = effect->baseEffect;
      const auto arch = mgef->GetArchetype();
      const auto av = mgef->data.primaryAV;
      if (arch == Arch::kCureDisease || arch == Arch::kCurePoison) return true;
      if (arch == Arch::kParalysis || arch == Arch::kFrenzy || arch == Arch::kDemoralize ||
          arch == Arch::kSlowTime) {
        return true;
      }
      const int vital = av == RE::ActorValue::kHealth    ? 0
                        : av == RE::ActorValue::kMagicka ? 1
                        : av == RE::ActorValue::kStamina ? 2
                                                         : -1;
      // A beneficial dual-value modifier on a vital fortifies it, and cancels
      // a restore of the same vital, as the old FortifyHealth tag did.
      if (arch == Arch::kDualValueModifier) {
        if (!mgef->IsHostile() && vital >= 0) fortifies[vital] = true;
        continue;
      }
      if (arch != Arch::kValueModifier && arch != Arch::kPeakValueModifier) continue;
      if (mgef->IsHostile()) {
        if (vital >= 0 || av == RE::ActorValue::kSpeedMult) return true;
        continue;
      }
      // A resistance, by the actor value it changes or by its resistVariable
      if (IsResistAV(av) || IsResistAV(mgef->data.resistVariable)) return true;
      if (vital < 0) continue;
      if (ClassifyVitalEffect(mgef, av) == VitalEffect::Fortify) {
        fortifies[vital] = true;
      } else {
        restores[vital] = true;
      }
      }
      // The old name fallback: "fortify <vital>" in the name made a restore
      // read as a fortify the effect scan could not tell apart.
      if (NameContains(name, "fortify health") && !NameContains(name, "damage")) fortifies[0] = true;
      if (NameContains(name, "fortify magicka") && !NameContains(name, "damage")) fortifies[1] = true;
      if (NameContains(name, "fortify stamina") && !NameContains(name, "damage")) fortifies[2] = true;
      for (int v = 0; v < 3; ++v) {
      if (restores[v] && !fortifies[v]) return true;
      }
      for (const std::string_view n : { "resist fire"sv, "fire resistance"sv, "resist frost"sv, "frost resistance"sv,
                                        "resist shock"sv, "shock resistance"sv, "resist magic"sv,
                                        "magic resistance"sv, "resist poison"sv, "poison resistance"sv,
                                        "cure disease"sv, "cure poison"sv }) {
      if (NameContains(name, n)) return true;
      }
      return false;
   }

   RE::Effect* ItemClassifier::GetCostliestEffect(const RE::AlchemyItem* item) noexcept
   {
      if (!item || item->effects.empty()) return nullptr;

      RE::Effect* costliestEffect = nullptr;
      float highestCost = 0.0f;  // Costs are non-negative

      // Duration scaling factor for effect cost calculation
      // Longer duration effects are more valuable (10s baseline)
      constexpr float DURATION_BASELINE_SECONDS = 10.0f;

      for (auto* effect : item->effects) {
      if (!effect || !effect->baseEffect) continue;

      // Calculate effect cost: baseCost * magnitude * duration factor
      float baseCost = effect->baseEffect->data.baseCost;
      float magnitude = effect->effectItem.magnitude;
      float duration = static_cast<float>(effect->effectItem.duration);

      // Duration factor: 1 for instant, scales with duration otherwise
      float durationFactor = (duration > 0.0f) ? (duration / DURATION_BASELINE_SECONDS) : 1.0f;
      float cost = baseCost * std::max(1.0f, magnitude) * durationFactor;

      if (cost > highestCost) {
        highestCost = cost;
        costliestEffect = effect;
      }
      }

      return costliestEffect;  // nullptr if no valid effects found
   }

   float ItemClassifier::GetPrimaryMagnitude(const RE::AlchemyItem* item) noexcept
   {
      auto* effect = GetCostliestEffect(item);
      return effect ? effect->effectItem.magnitude : 0.0f;
   }

   float ItemClassifier::GetPrimaryDuration(const RE::AlchemyItem* item) noexcept
   {
      auto* effect = GetCostliestEffect(item);
      return effect ? static_cast<float>(effect->effectItem.duration) : 0.0f;
   }

   bool ItemClassifier::NameContains(std::string_view name, std::string_view keyword) noexcept
   {
      // Case-insensitive search using std::search - no heap allocations
      auto caseInsensitiveEqual = [](char a, char b) noexcept {
      return std::tolower(static_cast<unsigned char>(a)) ==
             std::tolower(static_cast<unsigned char>(b));
      };

      return std::search(name.begin(), name.end(),
                         keyword.begin(), keyword.end(),
                         caseInsensitiveEqual) != name.end();
   }

   bool ItemClassifier::HasKeyword(const RE::AlchemyItem* item, std::string_view keywordEditorID) const noexcept
   {
      if (!item) return false;
      return HasKeyword(item->As<RE::BGSKeywordForm>(), keywordEditorID);
   }

   ItemClassifier::VitalEffect ItemClassifier::ClassifyVitalEffect(
      const RE::EffectSetting* mgef, RE::ActorValue av) noexcept
   {
      if (!mgef) return VitalEffect::Unknown;
      std::string_view restoreKw;
      std::string_view fortifyKw;
      switch (av) {
      case RE::ActorValue::kHealth:
      restoreKw = "MagicAlchRestoreHealth"; fortifyKw = "MagicAlchFortifyHealth"; break;
      case RE::ActorValue::kMagicka:
      restoreKw = "MagicAlchRestoreMagicka"; fortifyKw = "MagicAlchFortifyMagicka"; break;
      case RE::ActorValue::kStamina:
      restoreKw = "MagicAlchRestoreStamina"; fortifyKw = "MagicAlchFortifyStamina"; break;
      default:
      return VitalEffect::Unknown;
      }
      if (HasKeyword(mgef, restoreKw)) return VitalEffect::Restore;
      if (HasKeyword(mgef, fortifyKw)) return VitalEffect::Fortify;
      return VitalEffect::Unknown;
   }

   bool ItemClassifier::HasKeyword(
      const RE::BGSKeywordForm* keywordForm, std::string_view keywordEditorID) noexcept
   {
      if (!keywordForm) return false;

      for (uint32_t i = 0; i < keywordForm->GetNumKeywords(); ++i) {
      auto keywordOpt = keywordForm->GetKeywordAt(i);
      if (keywordOpt.has_value()) {
        auto* keyword = keywordOpt.value();
        if (keyword && keyword->GetFormEditorID() == keywordEditorID) {
           return true;
        }
      }
      }

      return false;
   }

   bool ItemClassifier::IsAlcohol(const RE::AlchemyItem* item, std::string_view name) noexcept
   {
      // TIER 1: Keyword-based detection (mod support - CACO, etc.)
      auto* keywordForm = item->As<RE::BGSKeywordForm>();
      if (HasKeyword(keywordForm, "VendorItemAlcohol") ||
          HasKeyword(keywordForm, "CACO_IsAlcohol") ||
          HasKeyword(keywordForm, "VendorItemSkooma")) {
         return true;
      }

      // TIER 1b: the drawback EFFECT every drink carries. The names below
      // missed Sujamma, Velvet LeChance, Stros M'Kai Rum, Cliff Racer and
      // White-Gold Tower (/code-review #155), and under vanilla survival each
      // of those also restores a little hunger, so they reached the Hungry
      // key as food. Vanilla marks the drawback MagicAlchHarmful (Damage
      // Stamina Regeneration); Apothecary MAG_DrinkAlcohol* / MAG_FoodItemDrugs;
      // LoreRim BOOB_AlcoholBadEffect / Feat_KW_Alcohol. Real food carries
      // none of them -- spoiled food's "Weak Stomach" has no keyword -- and a
      // poisoned cheese landing here keeps it off the Hungry key, which is
      // right anyway.
      for (const auto* effect : item->effects) {
         if (!effect || !effect->baseEffect) continue;
         const auto* base = effect->baseEffect;
         if (base->HasKeywordString("MagicAlchHarmful") ||
             base->HasKeywordString("MAG_DrinkAlcoholFortify") ||
             base->HasKeywordString("MAG_DrinkAlcoholDamage") ||
             base->HasKeywordString("MAG_FoodItemDrugs") ||
             base->HasKeywordString("BOOB_AlcoholBadEffect") ||
             base->HasKeywordString("Feat_KW_Alcohol")) {
            return true;
         }
      }

      // TIER 2: Name-based fallback for vanilla and untagged items
      // Full drink names (match anywhere in name, case-insensitive)
      if (NameContains(name, "alto wine") ||
          NameContains(name, "argonian ale") ||
          NameContains(name, "black-briar mead") ||
          NameContains(name, "honningbrew mead") ||
          NameContains(name, "nord mead") ||
          NameContains(name, "spiced wine") ||
          NameContains(name, "firebrand wine") ||
          NameContains(name, "colovian brandy") ||
          NameContains(name, "cyrodilic brandy") ||
          NameContains(name, "skooma") ||
          NameContains(name, "mazte") ||
          NameContains(name, "flin") ||
          NameContains(name, "shein") ||
          NameContains(name, "jagga") ||
          NameContains(name, "rotmeth") ||
          NameContains(name, "sujamma")) {
         return true;
      }

      // Vanilla cocktails with no drawback effect for TIER 1b to see:
      // Restore Stamina plus survival's hunger rider, nothing else. The WHOLE
      // name, because "Cliff Racer" is also a creature, and LoreRim's "Raw
      // Cliff Racer Tail" is meat (2026-09-29).
      for (const std::string_view cocktail : { "cliff racer"sv, "white-gold tower"sv, "velvet lechance"sv }) {
         if (name.size() == cocktail.size() && NameContains(name, cocktail)) {
            return true;
         }
      }

      // Generic terms — word-boundary check to avoid false positives
      // (e.g. " ale" in "Scale Armor", "wine" in "Wineberry")
      auto endsWithWordCI = [](std::string_view str, std::string_view suffix) noexcept {
         if (str.size() < suffix.size()) return false;
         size_t start = str.size() - suffix.size();
         // Suffix must be preceded by a space (or be the entire string)
         if (start > 0 && str[start - 1] != ' ') return false;
         for (size_t i = 0; i < suffix.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(str[start + i])) !=
                std::tolower(static_cast<unsigned char>(suffix[i])))
               return false;
         }
         return true;
      };

      auto startsWithWordCI = [](std::string_view str, std::string_view prefix) noexcept {
         if (str.size() < prefix.size()) return false;
         // Prefix must be followed by a space (or be the entire string)
         if (str.size() > prefix.size() && str[prefix.size()] != ' ') return false;
         for (size_t i = 0; i < prefix.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(str[i])) !=
                std::tolower(static_cast<unsigned char>(prefix[i])))
               return false;
         }
         return true;
      };

      constexpr std::string_view genericTerms[] = { "ale", "mead", "wine", "beer", "brandy", "rum" };
      for (auto term : genericTerms) {
         if (endsWithWordCI(name, term) || startsWithWordCI(name, term)) {
            return true;
         }
      }

      return false;
   }

   bool ItemClassifier::HasSoulGemKeyword(const RE::AlchemyItem* item) noexcept
   {
      if (!item) return false;

      auto* keywordForm = item->As<RE::BGSKeywordForm>();

      // Check against known soul gem keywords (direct scans, allocation-free)
      return HasKeyword(keywordForm, "SoulGemPetty") ||
             HasKeyword(keywordForm, "SoulGemLesser") ||
             HasKeyword(keywordForm, "SoulGemCommon") ||
             HasKeyword(keywordForm, "SoulGemGreater") ||
             HasKeyword(keywordForm, "SoulGemGrand") ||
             HasKeyword(keywordForm, "SoulGemBlack");
   }
}
