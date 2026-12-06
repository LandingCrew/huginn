// =============================================================================
// StateManager_MagicEffects.cpp - Player magic effects and buffs polling
// =============================================================================
// Part of StateManager implementation split (v0.6.x Phase 6)
// Polls: damage effects, buffs, vampire/werewolf status
// Updates: PlayerActorState.effects, PlayerActorState.buffs, vampire/werewolf flags
// Includes: CacheRaceFormIDs() helper
// =============================================================================

#include "../PCH.h"
#include "StateManager.h"
#include "StateConstants.h"
#include "../Profiling.h"
#include "../util/NameMatch.h"
#include "../effect/EffectCatalog.h"
#include "core/RefreshPass.h"   // the refresh pass (R8.1)
#include "core/ResistPotions.h"  // 0.24.29: the running resist potions

#include <cmath>

namespace Huginn::State
{
  // A disease the player may want to keep, so it is not one to cure:
  // Sanguinare Vampiris turns into vampirism, and Wintersun gives Peryite's
  // worshippers diseases as the god's gift (34 variants on LoreRim). By name,
  // as the Night Eye and warming matches below are -- nothing on the form
  // marks a disease as chosen.
  static bool IsChosenAffliction(const RE::MagicItem* spell)
  {
    const char* name = spell ? spell->GetName() : nullptr;
    if (!name) return false;
    const std::string_view n{ name };
    return n.find("Sanguinare Vampiris") != std::string_view::npos ||
           n.find("Peryite's Gift") != std::string_view::npos;
  }

  // R3 (0.23.41): the active effect that set drain_health or regen_suppressed,
  // for the transition line (core/EffectSourceLog.h).
  static std::string_view SpellTypeName(RE::MagicSystem::SpellType t)
  {
    using T = RE::MagicSystem::SpellType;
    switch (t) {
    case T::kSpell: return "spell";
    case T::kDisease: return "disease";
    case T::kPower: return "power";
    case T::kLesserPower: return "lesser power";
    case T::kAbility: return "ability";
    case T::kPoison: return "poison";
    case T::kEnchantment: return "enchantment";
    case T::kPotion: return "potion";
    case T::kIngredient: return "ingredient";
    case T::kLeveledSpell: return "leveled spell";
    case T::kAddiction: return "addiction";
    case T::kVoicePower: return "shout";
    case T::kStaffEnchantment: return "staff enchantment";
    case T::kScroll: return "scroll";
    default: return "other";
    }
  }

  static Core::Needs::EffectSource SourceOf(const RE::ActiveEffect* effect, const RE::EffectSetting* mgef,
                                            const RE::MagicItem* spell)
  {
    Core::Needs::EffectSource s;
    if (mgef) {
      s.effectID = mgef->GetFormID();
      if (const char* n = mgef->GetFullName()) s.effect = n;
    }
    if (spell) {
      s.spellID = spell->GetFormID();
      if (const char* n = spell->GetName()) s.spell = n;
      s.spellType = SpellTypeName(spell->GetSpellType());
    }
    if (effect) {
      s.magnitude = effect->magnitude;
      s.duration = effect->duration;
    }
    return s;
  }

  // 0.23.46 (selection log v3 only): one beneficial active effect into the
  // covered(i) table (core/Coverage.h). Its column is its magic effect's R2
  // class; its strength the value that column has in the cap of the item that
  // cast it -- the spell, potion or scroll, else the staff or worn piece (an
  // enchantment's source) -- or kNeutralStrength when that item is not in the
  // catalog or its cap lacks the column. Summon columns are counted, not added.
  static void AddCoverage(Core::Coverage::Active& out, const Effect::EffectCatalog& catalog,
                          const RE::ActiveEffect* effect, const RE::EffectSetting* mgef, const RE::MagicItem* spell)
  {
    const auto* cls = catalog.ClassOf(mgef->GetFormID());
    if (!cls) return;
    const Effect::CatalogEntry* src = spell ? catalog.Find(spell->GetFormID()) : nullptr;
    if (!src && effect->source) src = catalog.Find(effect->source->GetFormID());
    const float remaining = effect->duration > 0.0f ? std::max(0.0f, effect->duration - effect->elapsedSeconds)
                                                    : Core::Coverage::kNoTimer;
    for (const auto col : { cls->col, cls->col2 }) {
      const auto i = static_cast<std::size_t>(col);
      if (i >= Core::Effect::kColumnCount) continue;
      if (Core::Effect::kColumns[i].level != Core::Effect::Level::Specific) continue;
      if (Core::Coverage::IsSummonCountColumn(col)) continue;
      float strength = src ? Core::Effect::Get(src->cap, col) : 0.0f;
      if (!(strength > 0.0f)) strength = Core::Effect::kNeutralStrength;
      out.Add(col, strength, remaining);
    }
  }

  static Core::Coverage::CommandedActor::Kind CommandedKind(const RE::EffectSetting* mgef)
  {
    using K = Core::Coverage::CommandedActor::Kind;
    if (!mgef) return K::Other;
    switch (mgef->GetArchetype()) {
    case RE::EffectSetting::Archetype::kSummonCreature: return K::Summon;
    case RE::EffectSetting::Archetype::kReanimate: return K::Reanimate;
    default: return K::Other;
    }
  }

  // =============================================================================
  // RACE FORMID CACHING (v0.6.6)
  // =============================================================================
  // Performance optimization: Cache vampire/werewolf race FormIDs on first use
  // to avoid expensive std::strstr() calls on race EditorIDs every poll cycle.
  // =============================================================================

  void StateManager::CacheRaceFormIDs() noexcept
  {
    if (m_raceFormIDsCached) {
      return;  // Already cached
    }

    auto* dataHandler = RE::TESDataHandler::GetSingleton();
    if (!dataHandler) {
      return;  // Can't cache yet - try again next poll
    }

    // Iterate through all races and cache vampire/werewolf FormIDs
    for (auto* race : dataHandler->GetFormArray<RE::TESRace>()) {
      if (!race) continue;

      const char* editorID = race->GetFormEditorID();
      if (!editorID) continue;

      // Check for vampire races
      if (std::strstr(editorID, "Vampire")) {
        m_vampireRaceFormIDs.insert(race->GetFormID());
        logger::trace("[StateManager] Cached vampire race: {} (0x{:08X})", editorID, race->GetFormID());
      }

      // Check for werewolf beast form race
      if (std::strstr(editorID, "WerewolfBeast")) {
        m_werewolfBeastFormID = race->GetFormID();
        logger::trace("[StateManager] Cached werewolf beast form race: {} (0x{:08X})", editorID, race->GetFormID());
      }
      // Check for werewolf human form (has "Werewolf" but not "Beast")
      else if (std::strstr(editorID, "Werewolf")) {
        m_werewolfHumanFormID = race->GetFormID();
        logger::trace("[StateManager] Cached werewolf human form race: {} (0x{:08X})", editorID, race->GetFormID());
      }
    }

    m_raceFormIDsCached = true;
    logger::info("[StateManager] Cached {} vampire races, werewolf beast=0x{:08X}, werewolf human=0x{:08X}",
      m_vampireRaceFormIDs.size(), m_werewolfBeastFormID, m_werewolfHumanFormID);
  }

  // =============================================================================
  // MAGIC EFFECTS POLLING
  // =============================================================================

  bool StateManager::PollPlayerMagicEffects()
  {
    Huginn_ZONE_NAMED("PollPlayerMagicEffects");
    // OPTIMIZATION: Single iteration for both effects and buffs
    // (merged EffectsSensor + ActiveBuffsSensor)

    ActorEffects newEffects;
    ActorBuffs newBuffs;

    // Early null checks - if any fail, we skip processing but still update state at end
    // (Consolidated from duplicate early-exit blocks - v0.6.1 code review fix)
    auto* player = RE::PlayerCharacter::GetSingleton();
    if (!player) [[unlikely]] {
      // Critical error - player doesn't exist, reset to defaults
      std::unique_lock lock(m_playerMutex);
      m_playerState.effects = newEffects;
      m_playerState.buffs = newBuffs;
      return false;
    }

    // BUG FIX (v0.6.1): Must use AsMagicTarget(), NOT As<RE::MagicTarget>()
    // As<>() returns nullptr for PlayerCharacter even though it implements MagicTarget.
    // AsMagicTarget() is a virtual function that correctly returns the interface.
    auto* magicTarget = player->AsMagicTarget();
    if (!magicTarget) [[unlikely]] {
      // Critical error - magic target interface unavailable, reset to defaults
      std::unique_lock lock(m_playerMutex);
      m_playerState.effects = newEffects;
      m_playerState.buffs = newBuffs;
      return false;
    }

    auto* activeEffects = magicTarget->GetActiveEffectList();

    // R3 restore_pending_*: magnitude x remaining duration of the restores
    // still running (over-time potions, soups, Requiem/LoreRim heals). Read in
    // this same walk; kept in NeedSensorState, not in the scoring buffs.
    float pendingHealth = 0.0f;
    float pendingMagicka = 0.0f;
    float pendingStamina = 0.0f;

    // R3 thirst and regen_suppressed (0.23.31): both come from survival
    // ABILITIES, which the walk below otherwise skips. The forms they are
    // matched against are cached with the survival globals.
    CacheSurvivalGlobals();
    int thirstStage = 0;
    Core::Needs::RegenDebuffs survivalRegen;
    const char* survivalRegenSource = nullptr;  // the first such spell, for the log
    Core::Needs::EffectSource survivalRegenEffect;  // the same, for the regen_suppressed line
    // R3 regen_suppressed (0.23.41): the walk's own regen debuffs (spells,
    // potions, poisons, diseases), counted with LowersRegen as the survival
    // abilities are -- a zero-magnitude placeholder lowers nothing -- and the
    // first effect behind each need, for its transition line.
    Core::Needs::RegenDebuffs effectRegen;
    Core::Needs::EffectSource effectRegenSource;
    Core::Needs::EffectSource drainHealthSource;
    // Any ability defined in CC Survival's esl or DVSMP's esp: the need
    // stages, and two that are not stages but do lower regen -- Freezing
    // Water (health regen -100 swimming, -25 wet) and Addled (magicka and
    // stamina regen -30).
    const auto isSurvivalSpell = [this](const RE::MagicItem* s) {
      const RE::FormID id = s->GetFormID();
      if (id == m_ccLowerRegenSpellID) return false;  // always on in CC Survival: no stage
      return (m_ccSurvivalFile && m_ccSurvivalFile->IsFormInMod(id)) ||
             (m_dvsmpFile && m_dvsmpFile->IsFormInMod(id));
    };
    const auto regenVitalOf = [](RE::ActorValue av) {
      using V = Core::Needs::RegenVital;
      switch (av) {
        case RE::ActorValue::kHealRate:
        case RE::ActorValue::kHealRateMult: return V::Health;
        case RE::ActorValue::kMagickaRate:
        case RE::ActorValue::kMagickaRateMult: return V::Magicka;
        case RE::ActorValue::kStaminaRate:
        case RE::ActorValue::kStaminaRateMult: return V::Stamina;
        default: return V::None;
      }
    };

    // 0.23.46 (v3 log only): covered(i)'s table, filled in the same walk.
    auto& catalog = Effect::EffectCatalog::GetSingleton();
    const bool catalogReady = catalog.Ready();
    Core::Coverage::Active coverage;

    // R8.1 (0.23.55): the refresh pass's inputs, filled in the same walk: the
    // remaining time of every effect that sets an active-buff flag (each Add
    // sits beside the flag it times). Abilities are skipped above all of
    // them, so an ability never times a block.
    Core::Refresh::Inputs refresh;
    // 0.24.29: per element, the player's resist effects from a potion (not
    // food): they do not stack, so one running blocks the rest
    // (core/ResistPotions.h).
    std::array<Core::Refresh::Timer, Core::ResistPotions::kElementCount> potionResist{};
    // ... and the resist effects a spell, scroll or staff put on the player,
    // by effect form (the same spell again would only refresh one).
    Core::ResistPotions::CastEffects castResist;
    const float refreshSec = m_refreshPriorSec.load();

    // Single iteration over active effects (pattern from EffectsSensor.cpp)
    if (activeEffects) {
      for (auto* effect : *activeEffects) {
        if (!effect) continue;

        // Skip inactive effects
        if (effect->flags.any(RE::ActiveEffect::Flag::kInactive)) {
          continue;
        }

        auto* baseEffect = effect->GetBaseObject();
        if (!baseEffect) continue;

        // Skip passive ability effects (survival mode, racial abilities, perks)
        auto* spell = effect->spell;

        // R3, ahead of the ability skip: the survival need stages are
        // abilities. An inactive effect (its conditions fail: thirst on a
        // vampire) was skipped above, so only a stage that applies counts.
        // Thirst: which DVSMP stage ability is on. regen_suppressed: a
        // survival ability that lowers a regeneration rate -- LoreRim's
        // Hungry and worse put Health Regen Loss on HealRateMult
        // (100/200/400), Tired and worse Reduced Magicka Regeneration,
        // Thirsty and worse Stamina Regen Loss, Severely Dehydrated Health
        // Regen Loss 400; Freezing Water and Addled too. Fair to read: those
        // regen-loss effects are Hide-in-UI, but the player sees the stage
        // name (the HUD message and its Active Effects entry, "Hunger -
        // Hungry") and their own regeneration stop on the vitals bars. Only
        // survival abilities: a permanent one (the Atronach stone, Requiem's
        // vampire stages, perks, traits) would pin the need on for good.
        if (spell && spell->GetSpellType() == RE::MagicSystem::SpellType::kAbility) {
          if (m_thirstInstalled) {
            for (std::size_t i = 0; i < m_thirstStageSpells.size(); ++i) {
              if (spell == m_thirstStageSpells[i]) {
                thirstStage = std::max(thirstStage, static_cast<int>(i));
              }
            }
          }
          const auto vital = regenVitalOf(baseEffect->data.primaryAV);
          if (vital != Core::Needs::RegenVital::None && isSurvivalSpell(spell)) {
            const bool before = survivalRegen.Any();
            survivalRegen.Add(vital, baseEffect->IsDetrimental(), effect->magnitude);
            if (!before && survivalRegen.Any()) {
              survivalRegenSource = spell->GetName();
              survivalRegenEffect = SourceOf(effect, baseEffect, spell);
            }
          }
        }

        if (spell) {
          auto spellType = spell->GetSpellType();
          if (spellType == RE::MagicSystem::SpellType::kAbility ||
              spellType == RE::MagicSystem::SpellType::kAddiction) {
            // Warming stays out too, by name as well as by value: LoreRim's
            // "Fortify Warmth" is the NORD RACIAL passive, not Warming Aura's
            // effect, and matching it pinned hasWarmingEffect on for every
            // Nord (2026-09-29).
            continue;
          }
        }

        // R8.1: this effect's remaining seconds; kNoTimer for one with no
        // duration (a worn enchantment, a constant effect): it never ends, so
        // a block it holds is never due for its refresh.
        const float remainingSec = effect->duration > 0.0f
                                       ? std::max(0.0f, effect->duration - effect->elapsedSeconds)
                                       : Core::Refresh::kNoTimer;

        // 0.23.46: a beneficial effect (a buff, a worn enchantment, a restore
        // still running) covers its column for covered(i). Abilities stay out,
        // as above; a detrimental one never covers.
        if (catalogReady && !baseEffect->IsDetrimental()) {
          AddCoverage(coverage, catalog, effect, baseEffect, spell);
        }

        auto archetype = baseEffect->GetArchetype();

        // Night Eye built through kScript has no kNightEye archetype to find
        // below, so match the name (as the old spell classifier did, 0.24.57):
        // LoreRim's Transmute Night Eye kept the darkness weight up after it
        // was cast (2026-09-28).
        {
          const auto isNightEye = [](std::string_view name) {
            return Util::NameContainsWord(name, "night eye") &&
                   !Util::NameContainsWord(name, "dispel");
          };
          const char* effectName = baseEffect->GetFullName();
          if ((spell && isNightEye(spell->GetName())) ||
              (effectName && isNightEye(effectName))) {
            newBuffs.hasNightEye = true;
          }
        }

        // Warming: the old spell classifier's warming test (0.24.57), so a
        // cast or a warm meal silences the cold weight it was offered for.
        if (!baseEffect->IsDetrimental() &&
            (baseEffect->data.primaryAV == RE::ActorValue::kVariable09 ||
             baseEffect->HasKeywordString("CCSM_FortifyWarmth") ||
             baseEffect->HasKeywordString("Survival_MagicAlchFortifyWarmth") ||
             (spell && (Util::NameContainsWord(spell->GetName(), "warming") ||
                        Util::NameContainsWord(spell->GetName(), "warmth"))))) {
          newBuffs.hasWarmingEffect = true;
          refresh.warming.Add(remainingSec);
        }

        auto primaryAV = baseEffect->data.primaryAV;
        auto resistAV = baseEffect->data.resistVariable;
        float magnitude = effect->magnitude;

        // Disease and poison come from the SPELL's type, ahead of the archetype
        // switch. Most of both are value modifiers, whose cases below break out
        // before the resist-AV test in `default` ever ran: isDiseased saw 1 of
        // LoreRim's 94 diseases (`hg dump diseases`, 2026-10-03) -- disease
        // effects carry no resist AV at all, the engine resists them by spell
        // type -- and isPoisoned never fired in a 9-hour soak, a spider bite
        // and a Cure Poison from the menu included (2026-10-04 12:04). A poison
        // effect resisted by Poison Resist counts whatever delivered it.
        if (spell && baseEffect->IsDetrimental()) {
          const auto st = spell->GetSpellType();
          if (st == RE::MagicSystem::SpellType::kDisease && !IsChosenAffliction(spell)) {
            newEffects.isDiseased = true;
          }
          if (st == RE::MagicSystem::SpellType::kPoison ||
              resistAV == RE::ActorValue::kPoisonResist) {
            newEffects.isPoisoned = true;
          }
        }

#ifdef _DEBUG
        // Debug logging for buff detection
        // Wrapped in log level check to avoid GetFullName() overhead when trace disabled
        if (spdlog::default_logger()->should_log(spdlog::level::trace)) {
          bool isDetrimental = baseEffect->IsDetrimental();
          const char* effectName = baseEffect->GetFullName();
          logger::trace("[StateManager] Effect: '{}' | Archetype: {} | PrimaryAV: {} | ResistAV: {} | Detrimental: {} | Magnitude: {}",
            effectName ? effectName : "UNNAMED",
            static_cast<int>(archetype),
            static_cast<int>(primaryAV),
            static_cast<int>(resistAV),
            isDetrimental,
            magnitude);
        }
#endif

        // =============================================================================
        // REGEN BUFF/DEBUFF DETECTION (v0.6.6)
        // =============================================================================
        // Check for regen modifiers BEFORE archetype switch - these can appear
        // under multiple archetypes (ValueModifier, PeakValueModifier, etc.)
        // and we want to catch them all.
        bool isRegenEffect = false;

        // R3 regen_suppressed (0.23.41): the need's own count, beside the old
        // flags below (frozen: they also take a zero-magnitude detrimental
        // placeholder as a debuff).
        if (const auto vital = regenVitalOf(primaryAV); vital != Core::Needs::RegenVital::None) {
          const bool before = effectRegen.Any();
          effectRegen.Add(vital, baseEffect->IsDetrimental(), magnitude);
          if (!before && effectRegen.Any()) effectRegenSource = SourceOf(effect, baseEffect, spell);
        }

        // Health Regen
        if (primaryAV == RE::ActorValue::kHealRate ||
            primaryAV == RE::ActorValue::kHealRateMult) {
          isRegenEffect = true;
          if (baseEffect->IsDetrimental() || magnitude < 0.0f) {
            newBuffs.hasHealthRegenDebuff = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected HEALTH REGEN DEBUFF (mag: {})", magnitude);
#endif
          } else {
            newBuffs.hasHealthRegenBuff = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected HEALTH REGEN BUFF (mag: {})", magnitude);
#endif
          }
        }
        // Magicka Regen
        else if (primaryAV == RE::ActorValue::kMagickaRate ||
                 primaryAV == RE::ActorValue::kMagickaRateMult) {
          isRegenEffect = true;
          if (baseEffect->IsDetrimental() || magnitude < 0.0f) {
            newBuffs.hasMagickaRegenDebuff = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected MAGICKA REGEN DEBUFF (mag: {})", magnitude);
#endif
          } else {
            newBuffs.hasMagickaRegenBuff = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected MAGICKA REGEN BUFF (mag: {})", magnitude);
#endif
          }
        }
        // Stamina Regen
        else if (primaryAV == RE::ActorValue::kStaminaRate ||
                 primaryAV == RE::ActorValue::kStaminaRateMult) {
          isRegenEffect = true;
          if (baseEffect->IsDetrimental() || magnitude < 0.0f) {
            newBuffs.hasStaminaRegenDebuff = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected STAMINA REGEN DEBUFF (mag: {})", magnitude);
#endif
          } else {
            newBuffs.hasStaminaRegenBuff = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected STAMINA REGEN BUFF (mag: {})", magnitude);
#endif
          }
        }

        // =============================================================================
        // FORTIFY MAGIC SCHOOL DETECTION (v0.8.x)
        // =============================================================================
        // Check for Fortify School effects BEFORE archetype switch - these can appear
        // under kValueModifier or kPeakValueModifier (LORERIM uses kPeakValueModifier)
        // and we want to catch them all.
        bool isFortifySchoolEffect = false;

        if (!baseEffect->IsDetrimental() && magnitude > 0.0f) {
          // Base school AVs
          if (primaryAV == RE::ActorValue::kDestruction) {
            newBuffs.hasFortifyDestruction = true;
            isFortifySchoolEffect = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected FORTIFY DESTRUCTION (mag: {})", magnitude);
#endif
          } else if (primaryAV == RE::ActorValue::kConjuration) {
            newBuffs.hasFortifyConjuration = true;
            isFortifySchoolEffect = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected FORTIFY CONJURATION (mag: {})", magnitude);
#endif
          } else if (primaryAV == RE::ActorValue::kRestoration) {
            newBuffs.hasFortifyRestoration = true;
            isFortifySchoolEffect = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected FORTIFY RESTORATION (mag: {})", magnitude);
#endif
          } else if (primaryAV == RE::ActorValue::kAlteration) {
            newBuffs.hasFortifyAlteration = true;
            isFortifySchoolEffect = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected FORTIFY ALTERATION (mag: {})", magnitude);
#endif
          } else if (primaryAV == RE::ActorValue::kIllusion) {
            newBuffs.hasFortifyIllusion = true;
            isFortifySchoolEffect = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected FORTIFY ILLUSION (mag: {})", magnitude);
#endif
          }
          // LORERIM PowerModifier variants (AV 144-148 for schools)
          else if (primaryAV == RE::ActorValue::kDestructionPowerModifier) {
            newBuffs.hasFortifyDestruction = true;
            isFortifySchoolEffect = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected FORTIFY DESTRUCTION (LORERIM, mag: {})", magnitude);
#endif
          } else if (primaryAV == RE::ActorValue::kConjurationPowerModifier) {
            newBuffs.hasFortifyConjuration = true;
            isFortifySchoolEffect = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected FORTIFY CONJURATION (LORERIM, mag: {})", magnitude);
#endif
          } else if (primaryAV == RE::ActorValue::kRestorationPowerModifier) {
            newBuffs.hasFortifyRestoration = true;
            isFortifySchoolEffect = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected FORTIFY RESTORATION (LORERIM, mag: {})", magnitude);
#endif
          } else if (primaryAV == RE::ActorValue::kAlterationPowerModifier) {
            newBuffs.hasFortifyAlteration = true;
            isFortifySchoolEffect = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected FORTIFY ALTERATION (LORERIM, mag: {})", magnitude);
#endif
          } else if (primaryAV == RE::ActorValue::kIllusionPowerModifier) {
            newBuffs.hasFortifyIllusion = true;
            isFortifySchoolEffect = true;
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected FORTIFY ILLUSION (LORERIM, mag: {})", magnitude);
#endif
          }
        }

        // R3: an over-time restore of a vital (not instant: duration > 0).
        // Not a Fortify: those carry kRecover (the value goes back when the
        // effect ends; vanilla Fortify Health/Magicka/Stamina are flags
        // 0x00200802), and magnitude x duration of one is no pending restore
        // (Sleeping Tree Sap read 4500). The regen-buff test below still lumps
        // them in; it feeds scoring, so it is left as it was (frozen engine).
        if ((archetype == RE::EffectSetting::Archetype::kValueModifier ||
             archetype == RE::EffectSetting::Archetype::kPeakValueModifier) &&
            !baseEffect->IsDetrimental() &&
            !baseEffect->data.flags.all(RE::EffectSetting::EffectSettingData::Flag::kRecover) &&
            magnitude > 0.0f && effect->duration > 0.0f) {
          const float remaining = magnitude * std::max(effect->duration - effect->elapsedSeconds, 0.0f);
          if (primaryAV == RE::ActorValue::kHealth) {
            pendingHealth += remaining;
          } else if (primaryAV == RE::ActorValue::kMagicka) {
            pendingMagicka += remaining;
          } else if (primaryAV == RE::ActorValue::kStamina) {
            pendingStamina += remaining;
          }
        }

        // 0.24.29: a timed resistance (a value modifier on the element's AV)
        // from a potion or a cast: core/ResistPotions.h. A constant one (gear)
        // is the permanent resistance the threshold reads.
        if (archetype == RE::EffectSetting::Archetype::kValueModifier ||
            archetype == RE::EffectSetting::Archetype::kPeakValueModifier) {
          using E = Core::Refresh::Element;
          std::optional<E> element;
          switch (primaryAV) {
            case RE::ActorValue::kResistFire: element = E::fire; break;
            case RE::ActorValue::kResistFrost: element = E::frost; break;
            case RE::ActorValue::kResistShock: element = E::shock; break;
            case RE::ActorValue::kPoisonResist: element = E::poison; break;
            case RE::ActorValue::kResistMagic: element = E::magic; break;
            default: break;
          }
          if (element && !baseEffect->IsDetrimental() && magnitude > 0.0f && spell && remainingSec >= 0.0f) {
            if (spell->GetFormType() == RE::FormType::AlchemyItem) {
              if (!static_cast<RE::AlchemyItem*>(spell)->IsFood()) {
                potionResist[static_cast<std::size_t>(*element)].Add(remainingSec);
              }
            } else if (!Core::Refresh::RefreshDue(remainingSec, refreshSec)) {
              castResist.Add(baseEffect->GetFormID());
            }
          }
        }

        // Process effects by archetype (match ActiveBuffsSensor approach - don't rely on IsDetrimental flag)
        switch (archetype) {
          // BUFFS
          case RE::EffectSetting::Archetype::kNightEye:
            newBuffs.hasNightEye = true;
            break;

          case RE::EffectSetting::Archetype::kLight:
            newBuffs.hasLightSpell = true;
            break;

          case RE::EffectSetting::Archetype::kInvisibility:
            newBuffs.isInvisible = true;
            refresh.invisibility.Add(remainingSec);
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected INVISIBILITY");
#endif
            break;

          case RE::EffectSetting::Archetype::kValueModifier:
          case RE::EffectSetting::Archetype::kPeakValueModifier:
            // Armor buffs: any DamageResist modifier = armor spell active
            // Simplified from magnitude-based level detection (v0.12.x) for mod compatibility.
            // Mods (Ordinator, Apocalypse, etc.) change armor spell magnitudes, breaking
            // threshold-based classification. The recommendation engine handles preference.
            if (primaryAV == RE::ActorValue::kDamageResist) {
              newBuffs.hasArmorBuff = true;
              refresh.armor.Add(remainingSec);
            }
            // Water Breathing
            else if (primaryAV == RE::ActorValue::kWaterBreathing) {
              newBuffs.hasWaterBreathing = true;
              refresh.waterbreathing.Add(remainingSec);
#ifdef _DEBUG
              logger::trace("[StateManager] --> Detected WATER BREATHING");
#endif
            }
            // =============================================================================
            // RESTORE-OVER-TIME DETECTION (v0.6.6)
            // =============================================================================
            // Soups/stews (e.g., Vegetable Soup) use "Restore 1 HP/sec for 720s" which is
            // kValueModifier + kHealth, NOT kHealRateMult. Treat these as regen buffs
            // since they provide continuous healing similar to regen effects.
            // =============================================================================
            else if (!baseEffect->IsDetrimental() && magnitude > 0.0f) {
              // Restore Health over time (soups, slow-heal potions)
              if (primaryAV == RE::ActorValue::kHealth) {
                newBuffs.hasHealthRegenBuff = true;
#ifdef _DEBUG
                logger::trace("[StateManager] --> Detected RESTORE HEALTH over time (mag: {})", magnitude);
#endif
              }
              // Restore Magicka over time
              else if (primaryAV == RE::ActorValue::kMagicka) {
                newBuffs.hasMagickaRegenBuff = true;
#ifdef _DEBUG
                logger::trace("[StateManager] --> Detected RESTORE MAGICKA over time (mag: {})", magnitude);
#endif
              }
              // Restore Stamina over time (Vegetable Soup also restores stamina)
              else if (primaryAV == RE::ActorValue::kStamina) {
                newBuffs.hasStaminaRegenBuff = true;
#ifdef _DEBUG
                logger::trace("[StateManager] --> Detected RESTORE STAMINA over time (mag: {})", magnitude);
#endif
              }
            }
            // Check for debuffs with ValueModifier/PeakValueModifier archetype
            // Note: Regen detection moved before archetype switch (v0.6.6)
            //
            // Guard against false positives from permanent/quasi-permanent effects
            // (enchantments, perks, standing stones, CC Survival Mode penalties).
            // Only classify as an active drain if:
            //   - Enchantments (kEnchantment): NEVER — gear effects aren't combat drains
            //   - Diseases/Poisons (kDisease, kPoison): ALWAYS — even though duration == 0
            //   - Other spell types: only if finite AND short duration (< MAX_DRAIN_DURATION)
            //     CC Survival Mode uses kSpell + duration=99999; standing stones similar.
            //   - No spell reference: only if finite + short duration (likely script-applied)
            else if (baseEffect->IsDetrimental()) {
              bool isActiveDrain = false;
              if (spell) {
                auto st = spell->GetSpellType();
                if (st == RE::MagicSystem::SpellType::kEnchantment) {
                  isActiveDrain = false;  // Gear effects are not combat drains
                } else if (st == RE::MagicSystem::SpellType::kDisease ||
                           st == RE::MagicSystem::SpellType::kPoison) {
                  isActiveDrain = true;   // Diseases/poisons always count
                } else {
                  // Short-lived combat effects only (excludes survival penalties, standing stones)
                  isActiveDrain = (effect->duration > 0.0f &&
                                   effect->duration < EffectDetection::MAX_DRAIN_DURATION);
                }
              } else {
                isActiveDrain = (effect->duration > 0.0f &&
                                 effect->duration < EffectDetection::MAX_DRAIN_DURATION);
              }

              if (isActiveDrain) {
                if (primaryAV == RE::ActorValue::kHealth) {
                  if (!newEffects.hasHealthDrain) drainHealthSource = SourceOf(effect, baseEffect, spell);
                  newEffects.hasHealthDrain = true;
                } else if (primaryAV == RE::ActorValue::kMagicka) {
                  newEffects.hasMagickaPoison = true;
                } else if (primaryAV == RE::ActorValue::kStamina) {
                  newEffects.hasStaminaPoison = true;
                }
              }
            }
            break;

          case RE::EffectSetting::Archetype::kDualValueModifier:
            // Muffle (Fame AV)
            if (primaryAV == RE::ActorValue::kFame) {
              newBuffs.hasMuffle = true;
              refresh.muffle.Add(remainingSec);
#ifdef _DEBUG
              logger::trace("[StateManager] --> Detected MUFFLE");
#endif
            }
            break;

          case RE::EffectSetting::Archetype::kCloak:
            newBuffs.hasCloakActive = true;
            // Detect cloak type by resist variable
            if (resistAV == RE::ActorValue::kResistFire) {
              newBuffs.activeCloakType = EffectType::CloakFire;
            } else if (resistAV == RE::ActorValue::kResistFrost) {
              newBuffs.activeCloakType = EffectType::CloakFrost;
            } else if (resistAV == RE::ActorValue::kResistShock) {
              newBuffs.activeCloakType = EffectType::CloakShock;
            }
#ifdef _DEBUG
            logger::trace("[StateManager] --> Detected CLOAK (type: {})", static_cast<int>(newBuffs.activeCloakType));
#endif
            break;

          case RE::EffectSetting::Archetype::kSummonCreature:
            // NOTE: Don't set hasActiveSummon here - kSummonCreature archetype
            // shows active even if the summoned creature has died.
            // We check ProcessLists below to verify a living summon exists.
            break;

          // DEBUFFS - Check for damage over time effects
          default:
            if (baseEffect->IsDetrimental()) {
              // Check damage type by resist actor value
              if (resistAV == RE::ActorValue::kResistFire) {
                newEffects.isOnFire = true;
              } else if (resistAV == RE::ActorValue::kResistFrost) {
                newEffects.isFrozen = true;
              } else if (resistAV == RE::ActorValue::kResistShock) {
                newEffects.isShocked = true;
              }
              // Poison and disease are read above, by spell type. The disease
              // test that stood here keyed on Resist Disease, which only
              // attack spells carry (Ordinator's Bitter Wine) -- a false
              // positive, never a disease.
            }
            break;
        }
      }
    }

    // Check for active summons by verifying living summoned creatures exist
    // (pattern from ActiveBuffsSensor - more accurate than kSummonCreature archetype)
    // 0.23.46: counted, not just found (the summon filter compares the count
    // with the limit below), so the walk no longer stops at the first.
    int summonCount = 0;
    if (player) {
      auto* processLists = RE::ProcessLists::GetSingleton();
      if (processLists) {
        for (auto& actorHandle : processLists->highActorHandles) {
          auto actorPtr = actorHandle.get();
          if (!actorPtr) {
            continue;
          }
          auto* actor = actorPtr.get();
          if (!actor || actor->IsDead()) {
            continue;
          }

          // const: only comparing, not modifying the commanding actor
          const RE::Actor* commandingActor = actor->GetCommandingActor().get();
          if (commandingActor && commandingActor == player) {
            ++summonCount;
          }
        }
      }
    }
    newBuffs.hasActiveSummon = summonCount > 0;
    newBuffs.summonCount = static_cast<std::uint8_t>(std::min(summonCount, 255));

    // 0.23.46 (v3 log only): the actors the player commands, each with the
    // effect that made it -- its kind, its source (the spell or scroll, or the
    // staff for a staff's enchantment), its timer -- from the player's own
    // commanded-actor list. Thralls are logged apart from summons (doc 11
    // decision 3: whether they count is the user's test). The same walk
    // collects the spells the summon limit is evaluated with (below).
    std::vector<Core::Coverage::CommandedActor> commanded;
    std::vector<RE::MagicItem*> limitSpells;
    if (auto* process = player->GetActorRuntimeData().currentProcess; process && process->middleHigh) {
      for (auto& data : process->middleHigh->commandedActors) {
        auto actorPtr = data.commandedActor.get();
        auto* actor = actorPtr.get();
        if (!actor || actor->IsDead()) continue;
        Core::Coverage::CommandedActor entry;
        entry.actor = actor->GetFormID();
        if (const auto* ae = data.activeEffect) {
          entry.kind = CommandedKind(ae->GetBaseObject());
          const RE::TESForm* src = ae->source && ae->source->Is(RE::FormType::Weapon)
                                       ? static_cast<const RE::TESForm*>(ae->source)
                                       : static_cast<const RE::TESForm*>(ae->spell);
          entry.source = src ? src->GetFormID() : 0;
          entry.remaining = ae->duration > 0.0f ? std::max(0.0f, ae->duration - ae->elapsedSeconds)
                                                : Core::Coverage::kNoTimer;
          entry.elapsed = ae->elapsedSeconds;
          if (entry.kind != Core::Coverage::CommandedActor::Kind::Other && ae->spell &&
              std::find(limitSpells.begin(), limitSpells.end(), ae->spell) == limitSpells.end())
            limitSpells.push_back(ae->spell);
        }
        commanded.push_back(entry);
      }
    }

    // 0.23.46: the commanded-actor limit, as the engine computes it for a
    // cast: 1, through the player's perk entry points (Twin Souls adds 1; an
    // entry point may also set or multiply). The summon filter reads it.
    // Evaluated only while a summon is up -- the limit cannot matter with
    // none, and the perk machinery runs off this thread as little as it can.
    //
    // 0.24.24: the entry point has two condition tabs, Perk Owner and the
    // spell being cast (PerkConditionTabCount 2; EPMagic_SpellHasKeyword or
    // GetIsID on tab 1 is common: Vigilant, Kitty's spell packs, Ancient
    // Blood, the Necromancy CC, Undeath). The game passes that spell before
    // the result, so the call is (ep, owner, spell, &value). Leaving the
    // spell out made the engine read &limit as the spell and call through
    // its "vtable" -- the 2026-10-30 crash (rax 0xCCCCCCCC3F800000 = 1.0f
    // plus debug stack fill, under PerkEntryPointExtender's condition hook).
    // The limit is evaluated with each distinct spell of a live summon or
    // reanimated thrall (the casts the limit governs; an actor commanded by
    // any other effect, such as Bend Will, is left out) and the highest kept, so it
    // does not depend on the list's order. With no such spell the last value
    // stands (reset to 1 on every load, ResetTrackingState); a null spell is
    // never passed, since a tab-1 condition would read it the same way.
    // Per candidate spell would be exact (a tab-1 perk can raise one summon
    // spell's limit and not another's); that is a follow-up, since the
    // filter, covered(i), the upgrade gate and the v3 log all read one value.
    if (summonCount > 0 && !limitSpells.empty()) {
      float best = 0.0f;
      for (auto* spell : limitSpells) {
        float limit = 1.0f;
        RE::BGSEntryPoint::HandleEntryPoint(RE::BGSEntryPoint::ENTRY_POINT::kModCommandedActorLimit, player, spell, &limit);
        if (std::isfinite(limit)) best = std::max(best, limit);
      }
      if (best > 0.0f) m_summonLimit = best;
    }
    newBuffs.summonLimit = m_summonLimit;

    coverage.summons = summonCount;
    coverage.summonLimit = newBuffs.summonLimit;
    coverage.summonRemaining = Core::Coverage::OldestRemaining(commanded);
    // R8.1: the summon filter's block (the summon filter's own test), and the
    // timer of the summon a cast would dismiss -- the oldest -- which is what
    // covered(i) reads too, so the filter and covered(i) cannot disagree.
    refresh.summonBlocked = Core::Coverage::SummonLimitReached(summonCount, newBuffs.summonLimit);
    refresh.summonLeft = coverage.summonRemaining;
    {
      std::unique_lock lock(m_coverageMutex);
      m_coverage.valid = catalogReady;
      m_coverage.active = coverage;
      m_coverage.commanded = std::move(commanded);
    }

    // =============================================================================
    // VAMPIRE/WEREWOLF DETECTION (v0.6.6)
    // =============================================================================
    // Detect vampire stage and werewolf status for transformation context.
    // Uses cached FormIDs for performance (avoids std::strstr every poll).
    int newVampireStage = VampireThreshold::NOT_VAMPIRE;
    bool newIsWerewolf = false;
    bool newIsInBeastForm = false;

    // Ensure race FormIDs are cached (one-time initialization)
    if (!m_raceFormIDsCached) {
      const_cast<StateManager*>(this)->CacheRaceFormIDs();
    }

    // Vampire detection via Vampirism actor value
    // The Vampirism actor value ranges from 0-4 corresponding to vampire stages
    auto* actorValueOwner = player->AsActorValueOwner();
    if (actorValueOwner) {
      float vampirismValue = actorValueOwner->GetActorValue(RE::ActorValue::kVampirePerks);
      if (vampirismValue > 0.0f) {
        // Vampirism AV indicates vampire stage (1-4)
        newVampireStage = std::clamp(static_cast<int>(vampirismValue),
                                      VampireThreshold::STAGE_1,
                                      VampireThreshold::STAGE_4);
      }
    }

    // Alternative vampire detection: Check player race against cached vampire FormIDs
    // This handles cases where the actor value might not be set
    if (newVampireStage == VampireThreshold::NOT_VAMPIRE) {
      auto* race = player->GetRace();
      if (race && m_vampireRaceFormIDs.contains(race->GetFormID())) {
        // Found vampire race, assume stage 1 minimum
        newVampireStage = VampireThreshold::STAGE_1;
      }
    }

    // Werewolf detection: Check player race against cached werewolf FormIDs
    auto* race = player->GetRace();
    if (race) {
      RE::FormID raceFormID = race->GetFormID();

      // Check if currently in beast form
      if (m_werewolfBeastFormID != 0 && raceFormID == m_werewolfBeastFormID) {
        newIsWerewolf = true;
        newIsInBeastForm = true;
      }
      // Check for latent werewolf (not transformed)
      else if (m_werewolfHumanFormID != 0 && raceFormID == m_werewolfHumanFormID) {
        newIsWerewolf = true;
      }
    }

    // R3 transitions, at info (Release pins the logger there): the thirst
    // stage beside the DVSMP meter it came from -- the stage thresholds live
    // in DVSMP's DLL, so the meter is what to check them against -- and the
    // survival regen debuff with the spell that set it.
    if (thirstStage != m_lastThirstStage) {
      if (m_thirstInstalled) {
        logger::info("[StateManager] Thirst (DVSMP): stage {} -> {}, meter {:.0f}/{:.0f}"sv,
          m_lastThirstStage, thirstStage, m_thirstValue ? m_thirstValue->value : -1.0f,
          m_thirstMaxValue ? m_thirstMaxValue->value : -1.0f);
      }
      m_lastThirstStage = thirstStage;
    }
    if (survivalRegen != m_lastSurvivalRegen) {
      logger::info("[StateManager] Survival regen debuff: health={} (blocked={}) magicka={} stamina={} ({})"sv,
        survivalRegen.health, survivalRegen.healthBlocked, survivalRegen.magicka, survivalRegen.stamina,
        survivalRegenSource ? survivalRegenSource : "-");
      m_lastSurvivalRegen = survivalRegen;
    }
    // R3 (0.23.41): which effect turned drain_health and regen_suppressed on,
    // one line per transition (core/EffectSourceLog.h).
    if (auto line = m_drainHealthWatch.Update(newEffects.hasHealthDrain, drainHealthSource)) {
      logger::info("[StateManager] {}"sv, *line);
    }
    if (auto line = m_regenWatch.Update(effectRegen.Any() || survivalRegen.Any(),
                                        effectRegen.Any() ? effectRegenSource : survivalRegenEffect)) {
      logger::info("[StateManager] {}"sv, *line);
    }

    // R3: publish the pending restores, the thirst stage and the survival
    // regen debuff (not part of this poll's change flag).
    UpdateNeedSensors([&](NeedSensorState& n) {
      n.restoreHealthPending = pendingHealth;
      n.restoreMagickaPending = pendingMagicka;
      n.restoreStaminaPending = pendingStamina;
      n.thirstStage = thirstStage;
      n.thirstDetected = m_thirstInstalled;
      n.survivalRegen = survivalRegen;
      n.effectRegen = effectRegen;
    });

    // Update effects and buffs with change detection
    {
      std::unique_lock lock(m_playerMutex);
      // R8.1: which active-buff blocks are due for their refresh. A bit that
      // flips changes the buffs below, so the pipeline runs on it.
      {
        const auto& r = m_playerState.resistances;
        newBuffs.refreshDue = Core::Refresh::ComputeDue(refresh, refreshSec);
        if (newBuffs.refreshDue != m_lastRefreshDue) {
          logger::info("[StateManager] Refresh due: {} (window {:.1f}s)"sv,
            Core::Refresh::DueNames(newBuffs.refreshDue), m_refreshPriorSec.load());
          m_lastRefreshDue = newBuffs.refreshDue;
        }
        newBuffs.castResist = castResist;
        newBuffs.potionResist = Core::ResistPotions::RunningBits(potionResist, refreshSec);
        if (newBuffs.potionResist != m_lastPotionResist) {
          static constexpr std::array<const char*, Core::ResistPotions::kElementCount> kNames{
            "fire", "frost", "shock", "poison", "magic" };
          std::string names;
          for (std::size_t e = 0; e < kNames.size(); ++e) {
            if (!(newBuffs.potionResist & Core::ResistPotions::Bit(static_cast<Core::Refresh::Element>(e)))) continue;
            if (!names.empty()) names += ',';
            names += kNames[e];
          }
          logger::info("[StateManager] Resist potion running: {} (player fire {:.0f} frost {:.0f} shock {:.0f})"sv,
            names.empty() ? "none" : names, r.fire, r.frost, r.shock);
          m_lastPotionResist = newBuffs.potionResist;
        }
      }
      bool effectsChanged = (m_playerState.effects != newEffects);
      bool buffsChanged = (m_playerState.buffs != newBuffs);
      bool vampireChanged = (m_playerState.vampireStage != newVampireStage);
      bool werewolfChanged = (m_playerState.isWerewolf != newIsWerewolf ||
                              m_playerState.isInBeastForm != newIsInBeastForm);

      if (effectsChanged) {
        m_playerState.effects = newEffects;
#ifdef _DEBUG
        logger::trace("[StateManager] PlayerEffects changed"sv);
#endif
      }
      if (buffsChanged) {
        // The three buffs that silence an ambient weight, at info: a warm
        // meal whose cold prompt came back 20 s later had nothing in the log
        // to say whether the warming effect had ended (2026-09-29).
        if (m_playerState.buffs.hasWarmingEffect != newBuffs.hasWarmingEffect ||
            m_playerState.buffs.hasNightEye != newBuffs.hasNightEye ||
            m_playerState.buffs.hasLightSpell != newBuffs.hasLightSpell) {
          logger::info("[StateManager] Ambient buffs: warming={} nightEye={} light={}"sv,
            newBuffs.hasWarmingEffect, newBuffs.hasNightEye, newBuffs.hasLightSpell);
        }
        m_playerState.buffs = newBuffs;
#ifdef _DEBUG
        logger::trace("[StateManager] PlayerBuffs changed"sv);
#endif
      }

      // Update vampire/werewolf state (v0.6.6)
      if (vampireChanged || werewolfChanged) {
        m_playerState.vampireStage = newVampireStage;
        m_playerState.isWerewolf = newIsWerewolf;
        m_playerState.isInBeastForm = newIsInBeastForm;
#ifdef _DEBUG
        logger::trace("[StateManager] Transformation state changed: vampire={} werewolf={} beastForm={}",
          newVampireStage, newIsWerewolf, newIsInBeastForm);
#endif
      }

      // Log state changes at debug level (useful for troubleshooting).
      //
      // Gated on the SEVEN FLAGS THIS LINE PRINTS, not on effectsChanged, which
      // covers more state than the line shows: 78 of these in a 2026-09-23
      // session were byte-identical and all-false, because something outside
      // the printed set had moved. A line that says the same thing twice says
      // nothing, which is what CLAUDE.md's dedup rule is for.
      if (effectsChanged || buffsChanged) {
        // waterBreathing is printed because it silences BOTH the underwater
        // context rule and the DROWNING override, and "never detected under
        // water" and "thought you could already breathe" looked identical in a
        // log without it (2026-09-27, fully submerged, nothing surfaced).
        // 0.23.46: the summon count and limit replace the summon bool (the
        // filter compares them).
        const std::tuple<bool, bool, bool, int, float, bool, bool, bool, bool> printed{
          newBuffs.hasArmorBuff,
          newBuffs.hasCloakActive, newBuffs.isInvisible, newBuffs.summonCount, newBuffs.summonLimit,
          newBuffs.hasWaterBreathing,
          newEffects.isOnFire, newEffects.isPoisoned, newEffects.isFrozen };
        using PrintedFlags = std::tuple<bool, bool, bool, int, float, bool, bool, bool, bool>;
        static std::optional<PrintedFlags> lastPrinted;
        if (!lastPrinted || *lastPrinted != printed) {
        lastPrinted = printed;
        logger::debug("[StateManager] Magic state: armor={} cloak={} invis={} summons={}/{} waterBreathing={} | fire={} poison={} frost={}",
           newBuffs.hasArmorBuff,
           newBuffs.hasCloakActive, newBuffs.isInvisible, newBuffs.summonCount, newBuffs.summonLimit,
           newBuffs.hasWaterBreathing,
           newEffects.isOnFire, newEffects.isPoisoned, newEffects.isFrozen);
        }
      }

      // Stage 3b: Return true if any state changed
      return effectsChanged || buffsChanged || vampireChanged || werewolfChanged;
    }
  }

} // namespace Huginn::State
