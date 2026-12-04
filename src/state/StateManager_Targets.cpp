// =============================================================================
// StateManager_Targets.cpp - Target tracking polling (optimized)
// =============================================================================
// Part of StateManager implementation split (v0.6.x Phase 6)
// Polls: crosshair target, nearby enemies/allies, target vitals
// Updates: TargetCollection (primary + targets map)
// Includes: GetCachedActorType(), GetActorByFormID(), RemoveTarget(),
//           PruneStaleTargets(), CalculateTargetPriority()
//
// Optimizations (v0.12.x):
// - Merged DetectPrimaryTarget() Priority 2 loop with combat enemy scan (single pass)
// - Distance check before IsHostileToActor (cheap rejection before expensive faction check)
// - Cached ClassifyActor results (race string matching → FormID lookup)
// - Promoted processedAllies to member (avoids per-tick heap allocation)
// =============================================================================

#include "../PCH.h"
#include "StateManager.h"
#include "StateConstants.h"
#include "StateEvaluator.h"  // v0.6.11: For ClassifyActor
#include "HostileSight.h"    // 0.24.29: cast / ready elements only in sight
#include "../Profiling.h"
#include "core/TargetFamilies.h"
#include "core/TargetTracking.h"
#include "core/HardGates.h"     // 0.24.31: AllyAimHeld (no_ally_aimed)
#include "core/NeedSensorMath.h"   // 0.24.32: WoundFraction (ally_injured)
#include "core/AllyHeal.h"         // 0.24.37: the follower-heal override's teammates
#include "override/OverrideConfig.h"   // 0.24.56: the heal's reach (fCriticalAllyHealthMaxDistance)

namespace Huginn::State
{
   namespace
   {
      // R3 enemy_casting_<element>: the element of the spell an actor is
      // casting RIGHT NOW (its glow is on screen) -- never its spell list.
      // Bits: 1 fire, 2 frost, 4 shock, read off the casting spell's
      // harmful effects' resist actor value, the engine's own element.
      std::uint8_t SpellElementBits(const RE::MagicItem* spell)
      {
         std::uint8_t bits = 0;
         if (!spell) return bits;
         for (const auto* effect : spell->effects) {
            const auto* mgef = effect ? effect->baseEffect : nullptr;
            if (!mgef || !mgef->IsDetrimental()) continue;
            switch (mgef->data.resistVariable) {
            case RE::ActorValue::kResistFire: bits |= 1; break;
            case RE::ActorValue::kResistFrost: bits |= 2; break;
            case RE::ActorValue::kResistShock: bits |= 4; break;
            default: break;
            }
         }
         return bits;
      }

      std::uint8_t CastElementBits(RE::Actor* actor)
      {
         std::uint8_t bits = 0;
         for (auto source : { RE::MagicSystem::CastingSource::kLeftHand, RE::MagicSystem::CastingSource::kRightHand,
                              RE::MagicSystem::CastingSource::kOther }) {
            auto* caster = actor->GetMagicCaster(source);
            if (!caster || caster->state.get() == RE::MagicCaster::State::kNone) continue;
            bits |= SpellElementBits(caster->currentSpell);
         }
         return bits;
      }

      // 0.24.29: the element of a spell an actor holds READY in either hand
      // with its hands raised (the readied spell's hand art glows), same bits.
      // The equipped hands only: what it holds, never what it knows.
      std::uint8_t ReadyElementBits(RE::Actor* actor)
      {
         const auto* state = actor->AsActorState();
         if (!state || !state->IsWeaponDrawn()) return 0;
         std::uint8_t bits = 0;
         for (bool left : { false, true }) {
            auto* obj = actor->GetEquippedObject(left);
            bits |= SpellElementBits(obj ? obj->As<RE::SpellItem>() : nullptr);
         }
         return bits;
      }

      // R3 target_archer: a bow or crossbow in either hand (equipped weapons
      // are on the perception line's allowed list).
      bool HoldsRanged(RE::Actor* actor)
      {
         for (bool left : { false, true }) {
            const auto* obj = actor->GetEquippedObject(left);
            const auto* weap = obj ? obj->As<RE::TESObjectWEAP>() : nullptr;
            if (weap && (weap->IsBow() || weap->IsCrossbow())) return true;
         }
         return false;
      }

      // R3 target_summoned: a conjured creature (summon shader, a cast before it).
      bool IsSummon(RE::Actor* actor) { return actor->IsCommandedActor() || actor->IsSummoned(); }

      // The player's side (core/TargetTracking.h): a teammate, an actor the
      // player commands (a summon, a thrall), or one a teammate commands.
      bool IsPlayerSideActor(RE::Actor* actor, RE::PlayerCharacter* player)
      {
         const auto commander = actor->GetCommandingActor();
         RE::Actor* by = commander.get();
         return Core::Targets::IsPlayerSide(actor->IsPlayerTeammate(), by != nullptr && by == player,
                                            by != nullptr && by != player && by->IsPlayerTeammate());
      }

      // Per poll, the readings of the living combat hostiles.
      struct HostileNeeds
      {
         std::uint32_t families = 0;
         bool summoned = false;
         std::uint8_t castBits = 0;
         std::uint8_t readyBits = 0;   // 0.24.29: ReadyElementBits
         std::vector<std::uint32_t> sightRequest;   // 0.24.29: the hostiles HostileSight tests
      };
   }

   std::uint32_t StateManager::GetCachedFamilies(RE::Actor* actor)
   {
      const RE::FormID formID = actor->GetFormID();
      const auto* race = actor->GetRace();
      const RE::FormID raceID = race ? race->GetFormID() : 0;
      if (auto it = m_familyCache.find(formID); it != m_familyCache.end() && it->second.raceID == raceID) {
         return it->second.mask;
      }
      std::uint32_t mask = 0;
      if (race) {
         const auto* base = actor->GetActorBase();
         const char* edid = race->GetFormEditorID();
         const char* name = race->GetFullName();
         mask = Core::Needs::ClassifyFamilies(
            edid ? std::string_view{ edid } : std::string_view{},
            name ? std::string_view{ name } : std::string_view{},
            race->data.flags.all(RE::RACE_DATA::Flag::kFlies),
            [&](std::string_view kw) { return race->HasKeywordString(kw); },
            [&](std::string_view kw) { return base && base->HasKeywordString(kw); });
      }
      if (m_familyCache.size() >= kActorTypeCacheMax && !m_familyCache.contains(formID)) {
         m_familyCache.clear();
      }
      m_familyCache[formID] = { raceID, mask };
      return mask;
   }
   // =============================================================================
   // TARGET MANAGEMENT HELPERS
   // =============================================================================

   TargetType StateManager::GetCachedActorType(RE::Actor* actor)
   {
      const RE::FormID formID = actor->GetFormID();
      const auto* race = actor->GetRace();
      const RE::FormID raceID = race ? race->GetFormID() : 0;
      if (auto it = m_actorTypeCache.find(formID);
          it != m_actorTypeCache.end() && it->second.raceID == raceID) {
      return it->second.type;
      }

      // New actor, or its race changed since it was classified (transform).
      const TargetType type = StateEvaluator{}.ClassifyActor(actor);
      if (m_actorTypeCache.size() >= kActorTypeCacheMax &&
          !m_actorTypeCache.contains(formID)) {
      m_actorTypeCache.clear();
      }
      m_actorTypeCache[formID] = { raceID, type };
      return type;
   }

   RE::Actor* StateManager::GetActorByFormID(RE::FormID formID) noexcept
   {
      auto* form = RE::TESForm::LookupByID(formID);
      if (!form) return nullptr;
      return form->As<RE::Actor>();
   }

   void StateManager::RemoveTarget(RE::FormID formID) noexcept
   {
      m_targets.Remove(formID);
   }

   void StateManager::PruneStaleTargets(double nowSec) noexcept
   {
      // Remove targets that haven't been seen recently, dead ones 5 s after
      // their death, and ones past their release range (core/TargetTracking.h).
      // Seconds on the steady clock: until 0.23.41 the timeouts were compared
      // against game days and never fired, so a hostile killed off the
      // crosshair stayed counted alive until combat ended.
      std::vector<RE::FormID> toRemove;

      for (const auto& target : m_targets.targets) {
      // Differentiated ranges (v0.6.12): followers/hostiles 2048, non-follower
      // allies 512 -- the RELEASE radius, not the acquisition radius. Pruning
      // at the same 512 an ally is acquired at is what made the boundary flap:
      // added on one poll, dropped on the next, for an NPC doing nothing but
      // standing there. See TargetTracking::RANGE_RELEASE_MARGIN.
      const float releaseRangeSq = (target.isHostile || target.isFollower)
                                   ? TargetTracking::DETECTION_RELEASE_RANGE_SQ
                                   : TargetTracking::ALLY_RELEASE_RANGE_SQ;
      const Core::Targets::TrackedTiming timing{ target.lastSeenSec, target.isDead, target.deadSinceSec,
                                                 target.distanceToPlayerSq, releaseRangeSq };
      if (Core::Targets::PruneVerdict(timing, nowSec, TargetTracking::LAST_SEEN_TIMEOUT,
                                      TargetTracking::DEAD_ACTOR_TIMEOUT) != Core::Targets::PruneReason::Keep) {
        toRemove.push_back(target.actorFormID);
      }
      }

      for (RE::FormID formID : toRemove) {
      RemoveTarget(formID);
      }
   }

   float StateManager::CalculateTargetPriority(const TargetActorState& target) noexcept
   {
      return TargetCollection::CalculatePriority(target);
   }

   // =============================================================================
   // TARGET TRACKING POLLING
   // =============================================================================

   bool StateManager::PollTargets()
   {
      Huginn_ZONE_NAMED("PollTargets");

      auto* player = RE::PlayerCharacter::GetSingleton();
      if (!player) {
      std::unique_lock lock(m_targetsMutex);
      // Losing the player IS a change if we were tracking anything: report it
      // and reset the digest so the next real poll diffs against empty.
      const bool hadTargets = m_targets.primary.has_value() || !m_targets.targets.empty();
      m_targets.Clear();
      m_prevTargetDigest = TargetDigest{};
      m_allyAimLastSec = -1.0;   // 0.24.31: the ally-look hold ends with the player
      return hadTargets;
      }

      float gameTime = 0.0f;
      auto* calendar = RE::Calendar::GetSingleton();
      if (calendar) {
      gameTime = calendar->GetCurrentGameTime();
      }

      // Cache player position once (used throughout)
      const RE::NiPoint3 playerPos = player->GetPosition();

      // =========================================================================
      // PRIORITY 1: Crosshair / Sticky target detection (inlined from DetectPrimaryTarget)
      // =========================================================================
      // This never touches highActorHandles — just crosshair raycast + FormID lookup.

      RE::Actor* crosshairOrStickyActor = nullptr;
      bool crosshairHit = false;   // the [Target] line's rule: crosshair, else sticky

      // Try crosshair first
      auto* crosshairData = RE::CrosshairPickData::GetSingleton();
      if (crosshairData) {
      if (auto targetRefPtr = crosshairData->targetActor.get()) {
        crosshairOrStickyActor = targetRefPtr.get()->As<RE::Actor>();
      }
      if (!crosshairOrStickyActor) {
        if (auto targetRef = crosshairData->target.get()) {
           crosshairOrStickyActor = targetRef.get()->As<RE::Actor>();
        }
      }
      }

      const bool hasValidTime = (calendar != nullptr);

      if (crosshairOrStickyActor) {
      crosshairHit = true;
      // Crosshair detected an actor — update sticky state
#ifdef _DEBUG
      logger::trace("[StateManager] Crosshair HIT actor (FormID: {:08X})"sv, crosshairOrStickyActor->GetFormID());
#endif
      if (hasValidTime) {
        m_stickyTargetFormID = crosshairOrStickyActor->GetFormID();
        m_stickyTargetLastSeenTime = gameTime;
      }
      } else {
      // Crosshair missed — try sticky target recovery
#ifdef _DEBUG
      logger::trace("[StateManager] Crosshair MISSED, stickyFormID={:08X}, hasValidTime={}"sv,
                    m_stickyTargetFormID, hasValidTime);
#endif

      if (hasValidTime && m_stickyTargetFormID != 0) {
        float timeSinceLastSeen = gameTime - m_stickyTargetLastSeenTime;

        if (timeSinceLastSeen < 0.0f) {
#ifdef _DEBUG
           float timeSinceLastSeenMs = timeSinceLastSeen * VitalTracking::GAME_DAYS_TO_REAL_SECONDS * 1000.0f;
           logger::trace("[StateManager] Game time went backwards ({:.1f}ms), clearing sticky target"sv, timeSinceLastSeenMs);
#endif
           m_stickyTargetFormID = 0;
        } else if (timeSinceLastSeen < CrosshairHysteresis::PERSISTENCE_TIMEOUT_DAYS) {
           RE::Actor* stickyActor = GetActorByFormID(m_stickyTargetFormID);

           if (stickyActor && !stickyActor->IsDead() &&
               !stickyActor->IsDisabled() && !stickyActor->IsDeleted()) {
            RE::NiPoint3 actorPos = stickyActor->GetPosition();
            float dx = actorPos.x - playerPos.x;
            float dy = actorPos.y - playerPos.y;
            float dz = actorPos.z - playerPos.z;
            float distSq = dx * dx + dy * dy + dz * dz;

            if (distSq <= CrosshairHysteresis::MAX_STICKY_RANGE_SQ) {
#ifdef _DEBUG
              float timeSinceLastSeenMs = timeSinceLastSeen * VitalTracking::GAME_DAYS_TO_REAL_SECONDS * 1000.0f;
              logger::trace("[StateManager] STICKY SUCCESS (FormID: {:08X}, age: {:.1f}ms, dist: {:.0f})"sv,
                            m_stickyTargetFormID, timeSinceLastSeenMs, std::sqrt(distSq));
#endif
              crosshairOrStickyActor = stickyActor;
            }
#ifdef _DEBUG
            else {
              logger::trace("[StateManager] STICKY FAIL: out of range (dist: {:.0f} > {:.0f})"sv,
                            std::sqrt(distSq), std::sqrt(CrosshairHysteresis::MAX_STICKY_RANGE_SQ));
            }
#endif
           }
#ifdef _DEBUG
           else {
            logger::trace("[StateManager] STICKY FAIL: actor invalid (ptr={}, dead={}, disabled={}, deleted={})"sv,
                          stickyActor != nullptr,
                          stickyActor ? stickyActor->IsDead() : false,
                          stickyActor ? stickyActor->IsDisabled() : false,
                          stickyActor ? stickyActor->IsDeleted() : false);
           }
#endif
        }
#ifdef _DEBUG
        else {
           float timeSinceLastSeenMs = timeSinceLastSeen * VitalTracking::GAME_DAYS_TO_REAL_SECONDS * 1000.0f;
           logger::trace("[StateManager] STICKY FAIL: timeout expired ({:.1f}ms > {:.1f}ms)"sv,
                         timeSinceLastSeenMs,
                         CrosshairHysteresis::PERSISTENCE_TIMEOUT_SEC * 1000.0f);
        }
#endif

        // Clear sticky if recovery failed
        if (!crosshairOrStickyActor) {
           m_stickyTargetFormID = 0;
        }
      } else if (!hasValidTime) {
        m_stickyTargetFormID = 0;
      }
      }

      // =========================================================================
      // MAIN LOCK SECTION — update targets collection
      // =========================================================================
      bool changed = false;
      HostileNeeds hostileNeeds;        // R3: this poll's living combat hostiles
      bool followerBleedout = false;    // R3: a teammate down on one knee
      float followerHealthMissing = 0.0f;   // 0.24.32: the share of their health the most hurt teammate is missing
      // 0.24.37: the follower-heal override's teammates (core/AllyHeal.h)
      std::array<Core::AllyHeal::Teammate, Core::AllyHeal::kMaxTeammates> healableAllies{};
      std::size_t healableAllyCount = 0;
      // 0.24.56: no_ally_aimed's pass for heals, from every teammate this
      // poll walks (not the capped list above), with the last poll's answer
      // for the reach's release margin (core/HardGates.h AllyNeedsHealInReach).
      bool allyDownInReach = false;
      const bool allyDownWasOpen = m_targets.allyDown;
      const float allyHealReach = Core::Gate::AllyHealReach(Override::Config::CRITICAL_ALLY_HEALTH_MAX_DISTANCE(),
         Override::Defaults::CRITICAL_ALLY_HEALTH_MAX_DISTANCE);
      bool playerSummonNear = false;    // R3: the player's own summon or thrall in range (0.23.41)
      bool scoringArcher = false;
      float soleTtk = -1.0f;
      ScoringPick scoringPick;          // the [Target] / [Actors] logs (0.23.39)
      const double nowSec = NeedClock::Now();
      {
      std::unique_lock lock(m_targetsMutex);

      // Raw engine flag to ENTER, so hostiles are acquired the moment combat
      // starts rather than after COMBAT_ENTER; the published (debounced) flag
      // to LEAVE. The engine drops IsInCombat for a moment mid-fight -- an
      // enemy breaking line of sight -- and reading it raw here erased every
      // hostile and skipped the closest-hostile scan on that poll:
      // Enemies One->None->One four times in 14 s with Combat: never flipping
      // (LoreRim 2026-10-01 18:17:47). The published flag holds through
      // COMBAT_EXIT, which is the window those flips fit inside. Same thread
      // as PollPlayerPosition, the debouncer's only writer.
      const bool inCombat = player->IsInCombat() || m_combatDebounce.Value();
      if (crosshairOrStickyActor && !crosshairOrStickyActor->IsDead() &&
          IsPlayerSideActor(crosshairOrStickyActor, player)) {
        m_allyAimLastSec = nowSec;
      }
      m_targets.allyInCrosshair = Core::Gate::AllyAimHeld(m_allyAimLastSec, nowSec);

      // Clear SECONDARY ENEMY targets when leaving combat (preserve primary + allies)
      if (!inCombat && !m_targets.targets.empty()) {
        RE::FormID primaryFormID = crosshairOrStickyActor ? crosshairOrStickyActor->GetFormID() : 0;

        std::erase_if(m_targets.targets, [primaryFormID](const auto& target) {
           if (target.actorFormID == primaryFormID) return false;
           if (!target.isHostile) return false;
           return true;
        });

#ifdef _DEBUG
        logger::trace("[StateManager] Cleared hostile secondary targets (exited combat), primary and allies preserved"sv);
#endif
      }

      // =========================================================================
      // PRIORITY 2: Merged single-pass combat loop (Opt 1 + Opt 2)
      // =========================================================================
      // In combat with no crosshair/sticky target, we need to find the closest
      // hostile as primary. Previously this was a separate loop in DetectPrimaryTarget.
      // Now we find closestHostile AND build secondary TargetActorState entries in
      // one pass, with distance checked BEFORE IsHostileToActor for early rejection.
      // =========================================================================

      RE::Actor* closestHostile = nullptr;
      float closestHostileDistSq = FLT_MAX;

      if (inCombat) {
        auto* processLists = RE::ProcessLists::GetSingleton();
        if (processLists) {
           RE::FormID crosshairFormID = crosshairOrStickyActor ? crosshairOrStickyActor->GetFormID() : 0;

           for (auto& actorHandle : processLists->highActorHandles) {
            auto actorPtr = actorHandle.get();
            if (!actorPtr) continue;

            RE::Actor* actor = actorPtr.get();

            // Validate 3D loaded
            auto* actor3D = actor->Get3D();
            if (!actor3D) continue;

            if (actor == player || actor->IsDead() ||
                actor->IsDisabled() || actor->IsDeleted()) {
              continue;
            }

            // --- Opt 2: Distance BEFORE IsHostileToActor ---
            // GetPosition is cheap arithmetic; IsHostileToActor does faction/crime checks.
            // Most actors in cities are far away and fail the cheap distance check.
            RE::NiPoint3 actorPos = actor->GetPosition();
            float dx = actorPos.x - playerPos.x;
            float dy = actorPos.y - playerPos.y;

            // Quick 2D distance rejection, at the RELEASE range so the
            // hysteresis below is reachable at all (same correction as the
            // ally loop; see RANGE_RELEASE_MARGIN).
            float distSq2D = dx * dx + dy * dy;
            if (distSq2D > TargetTracking::DETECTION_RELEASE_RANGE_SQ) [[likely]] {
              continue;
            }

            // Full 3D distance
            float dz = actorPos.z - playerPos.z;
            float distSq = distSq2D + dz * dz;

            if (distSq > TargetTracking::DETECTION_RELEASE_RANGE_SQ) {
              continue;
            }

            // Now do the expensive hostility check (only for actors in range)
            if (!actor->IsHostileToActor(player)) {
              continue;
            }
            // 0.23.41: the player's side is never a hostile, whatever the
            // faction test says -- the staff's own Flame Atronach read as a
            // hostile daedra in a draugr fight (core/TargetTracking.h).
            if (IsPlayerSideActor(actor, player)) {
              continue;
            }

            RE::FormID formID = actor->GetFormID();

            // Acquire at 2048, hold to 2176. PruneStaleTargets releases
            // hostiles at the wider radius, so without the matching hold here
            // an enemy at 2100 would stop refreshing lastSeenSec and die to
            // LAST_SEEN_TIMEOUT 3 s later carrying a stale distance -- the
            // acquire/prune disagreement this margin exists to remove.
            if (distSq > TargetTracking::DETECTION_RANGE_SQ &&
                m_targets.Find(formID) == nullptr) {
              continue;
            }

            // Track closest hostile for Priority 2 fallback
            if (distSq < closestHostileDistSq) {
              closestHostileDistSq = distSq;
              closestHostile = actor;
            }

            // R3: the union of the living COMBAT hostiles -- each in combat
            // itself, not merely hostile and near (a sleeping draugr in the
            // next room is not in the fight) -- with no line-of-sight logic
            // (the user 2026-10-08). The crosshair one included.
            if (actor->IsInCombat()) {
              hostileNeeds.families |= GetCachedFamilies(actor);
              hostileNeeds.summoned |= IsSummon(actor);
              // 0.24.29: a cast or a readied spell counts only for a hostile
              // in the player's line of sight (HostileSight.h; the main-thread
              // hook tests the ones named here, so a newcomer counts from the
              // next poll). Health lost to an element needs no sight.
              const std::uint8_t cast = actor->IsCasting(nullptr) ? CastElementBits(actor) : 0;
              const std::uint8_t ready = ReadyElementBits(actor);
              if ((cast | ready) != 0) {
                hostileNeeds.sightRequest.push_back(formID);
                if (HostileSight::Sees(formID)) {
                  hostileNeeds.castBits |= cast;
                  hostileNeeds.readyBits |= ready;
                }
              }
            }

            // Skip building secondary state if this is the crosshair target
            // (it will be fully built as the primary below)
            if (formID == crosshairFormID) {
              continue;
            }

            // Build secondary target state
            TargetActorState targetState;
            targetState.actorFormID = formID;
            targetState.source = TargetSource::NearbyEnemy;
            targetState.lastSeenSec = nowSec;
            targetState.distanceToPlayerSq = distSq;
            targetState.isHostile = true;
            targetState.isDead = false;

            // Vitals polling optimization for secondary targets
            const auto* existing = m_targets.Find(formID);
            const bool withinVitalsRange = (distSq <= TargetVitalsPolling::VITALS_POLL_DISTANCE_SQ);
            const bool needsVitalsPoll = !existing ||
              (withinVitalsRange && existing->NeedsVitalsPoll(gameTime, TargetVitalsPolling::SECONDARY_VITALS_INTERVAL_MS));

            if (needsVitalsPoll) {
              auto* actorValueOwner = actor->AsActorValueOwner();
              if (actorValueOwner) {
                float currentHealth = actorValueOwner->GetActorValue(RE::ActorValue::kHealth);
                float maxHealth = actorValueOwner->GetPermanentActorValue(RE::ActorValue::kHealth);
                if (maxHealth > 0.0f) {
                   targetState.vitals.health = std::clamp(currentHealth / maxHealth, 0.0f, 1.0f);
                   targetState.vitals.maxHealth = maxHealth;
                }

                float currentMagicka = actorValueOwner->GetActorValue(RE::ActorValue::kMagicka);
                float maxMagicka = actorValueOwner->GetPermanentActorValue(RE::ActorValue::kMagicka);
                if (maxMagicka > 0.0f) {
                   targetState.vitals.magicka = std::clamp(currentMagicka / maxMagicka, 0.0f, 1.0f);
                   targetState.vitals.maxMagicka = maxMagicka;
                }

                float currentStamina = actorValueOwner->GetActorValue(RE::ActorValue::kStamina);
                float maxStamina = actorValueOwner->GetPermanentActorValue(RE::ActorValue::kStamina);
                if (maxStamina > 0.0f) {
                   targetState.vitals.stamina = std::clamp(currentStamina / maxStamina, 0.0f, 1.0f);
                   targetState.vitals.maxStamina = maxStamina;
                }
              }
              targetState.lastVitalsPollTime = gameTime;
            } else {
              targetState.vitals = existing->vitals;
              targetState.lastVitalsPollTime = existing->lastVitalsPollTime;
            }

            targetState.isCasting = actor->IsCasting(nullptr);

            // Mage detection
            {
              const auto* leftHand = actor->GetEquippedObject(true);
              const auto* rightHand = actor->GetEquippedObject(false);
              bool isMage = false;
              if (leftHand && leftHand->Is(RE::FormType::Spell)) {
                isMage = true;
              }
              if (rightHand && rightHand->Is(RE::FormType::Spell)) {
                isMage = true;
              }
              targetState.isMage = isMage;
            }

            // Opt 3: Cached actor type (avoids per-poll race string matching)
            targetState.targetType = GetCachedActorType(actor);

            // Stagger status
            auto* targetActorState = actor->AsActorState();
            if (targetActorState) {
              targetState.isStaggered = targetActorState->actorState2.staggered != 0;
            }

            targetState.priority = TargetCollection::CalculatePriority(targetState);

            // Evict lowest-priority target if at capacity (skip if new target is worse)
            if (!m_targets.Contains(formID) && !m_targets.EvictIfFull(targetState.priority)) {
              continue;
            }
            m_targets.InsertOrUpdate(formID, targetState);
           }
        }
      }

      // =========================================================================
      // Resolve primary actor: crosshair/sticky takes priority, then closestHostile
      // =========================================================================
      RE::Actor* primaryActor = crosshairOrStickyActor ? crosshairOrStickyActor : closestHostile;

      // Update primary target
      if (primaryActor) {
        RE::FormID formID = primaryActor->GetFormID();

        TargetActorState primaryState;
        primaryState.actorFormID = formID;
        primaryState.source = TargetSource::Crosshair;  // Simplified
        primaryState.lastSeenSec = nowSec;

        // Get vitals (health, magicka, stamina)
        auto* actorValueOwner = primaryActor->AsActorValueOwner();
        if (actorValueOwner) {
           float currentHealth = actorValueOwner->GetActorValue(RE::ActorValue::kHealth);
           float maxHealth = actorValueOwner->GetPermanentActorValue(RE::ActorValue::kHealth);
           if (maxHealth > 0.0f) {
            primaryState.vitals.health = std::clamp(currentHealth / maxHealth, 0.0f, 1.0f);
            primaryState.vitals.maxHealth = maxHealth;
           }

           float currentMagicka = actorValueOwner->GetActorValue(RE::ActorValue::kMagicka);
           float maxMagicka = actorValueOwner->GetPermanentActorValue(RE::ActorValue::kMagicka);
           if (maxMagicka > 0.0f) {
            primaryState.vitals.magicka = std::clamp(currentMagicka / maxMagicka, 0.0f, 1.0f);
            primaryState.vitals.maxMagicka = maxMagicka;
           }

           float currentStamina = actorValueOwner->GetActorValue(RE::ActorValue::kStamina);
           float maxStamina = actorValueOwner->GetPermanentActorValue(RE::ActorValue::kStamina);
           if (maxStamina > 0.0f) {
            primaryState.vitals.stamina = std::clamp(currentStamina / maxStamina, 0.0f, 1.0f);
            primaryState.vitals.maxStamina = maxStamina;
           }
        }
        primaryState.lastVitalsPollTime = gameTime;

        // Get distance
        RE::NiPoint3 targetPos = primaryActor->GetPosition();
        float dx = targetPos.x - playerPos.x;
        float dy = targetPos.y - playerPos.y;
        float dz = targetPos.z - playerPos.z;
        primaryState.distanceToPlayerSq = dx * dx + dy * dy + dz * dz;

        // Get hostility: never the player's side (0.23.41, core/TargetTracking.h)
        primaryState.isHostile = Core::Targets::CountsAsHostile(primaryActor->IsHostileToActor(player),
                                                                IsPlayerSideActor(primaryActor, player));

        // Get dead status; a corpse keeps the time its death was first seen
        {
           const auto* existing = m_targets.Find(formID);
           const auto death = Core::Targets::NoteDeath(existing && existing->isDead,
               existing ? existing->deadSinceSec : -1.0, primaryActor->IsDead(), nowSec);
           primaryState.isDead = death.dead;
           primaryState.deadSinceSec = death.deadSinceSec;
        }

        // Get follower status
        primaryState.isFollower = primaryActor->IsPlayerTeammate();

        // Get casting status
        primaryState.isCasting = primaryActor->IsCasting(nullptr);

        // Mage detection
        {
           const auto* leftHand = primaryActor->GetEquippedObject(true);
           const auto* rightHand = primaryActor->GetEquippedObject(false);
           bool isMage = false;
           if (leftHand && leftHand->Is(RE::FormType::Spell)) {
            isMage = true;
           }
           if (rightHand && rightHand->Is(RE::FormType::Spell)) {
            isMage = true;
           }
           primaryState.isMage = isMage;
        }

        // Opt 3: Cached actor type
        primaryState.targetType = GetCachedActorType(primaryActor);

        // Stagger status
        auto* actorState = primaryActor->AsActorState();
        if (actorState) {
           primaryState.isStaggered = actorState->actorState2.staggered != 0;
        }

        primaryState.priority = TargetCollection::CalculatePriority(primaryState);

        m_targets.InsertOrUpdate(formID, primaryState);
        m_targets.primary = primaryState;
      } else {
        if (m_targets.primary.has_value()) {
           m_targets.primary.reset();
        }
      }

      // =========================================================================
      // FOLLOWER SCANNING (v0.6.10 bugfix: moved outside combat)
      // =========================================================================
      // Scan for nearby allies (player teammates) ALWAYS (not just in combat).
      // Scans highActorHandles only: the middle-high and middle-low lists
      // were dropped for cost, so a distant ally in a lower process level is
      // not found (v0.6.12 scanned all three).
      // =========================================================================
      {
        auto* processLists = RE::ProcessLists::GetSingleton();
        if (processLists) {
           RE::FormID primaryFormID = primaryActor ? primaryActor->GetFormID() : 0;

           // Bonus: Reuse member set instead of per-tick heap allocation
           m_processedAllies.clear();

           // Lambda to process a single ally actor
           // Opt 2: Distance check BEFORE IsHostileToActor in ally scan
           auto processAlly = [&](RE::Actor* ally) {
            if (!ally) {
              return false;
            }

            // Validate 3D loaded (fixes EXCEPTION_ACCESS_VIOLATION crash v0.7.9)
            auto* actor3D = ally->Get3D();
            if (!actor3D) {
#ifdef _DEBUG
              logger::trace("[StateManager] Rejected ally FormID {:08X} - 3D not loaded (likely stale handle)"sv,
                            ally->GetFormID());
#endif
              return false;
            }

            if (ally == player || ally->IsDead() ||
                ally->IsDisabled() || ally->IsDeleted()) {
              return false;
            }

            // --- Opt 2: Coarse distance gate BEFORE IsHostileToActor ---
            // Use the RELEASE range as the cheap upper bound, not the
            // acquisition range. Gating at DETECTION_RANGE_SQ made the
            // teammate hysteresis below unreachable -- nothing past 2048 ever
            // got far enough to be offered the 2176 release radius, so a
            // tracked follower drifting to 2100 stopped refreshing
            // lastSeenSec and died to LAST_SEEN_TIMEOUT three seconds later,
            // which is the exact failure the hysteresis was added to prevent.
            // Raised in review of #122.
            RE::NiPoint3 allyPos = ally->GetPosition();
            float dx = allyPos.x - playerPos.x;
            float dy = allyPos.y - playerPos.y;

            float distSq2D = dx * dx + dy * dy;
            if (distSq2D > TargetTracking::DETECTION_RELEASE_RANGE_SQ) [[likely]] {
              return false;
            }

            float dz = allyPos.z - playerPos.z;
            float distSq = distSq2D + dz * dz;

            if (distSq > TargetTracking::DETECTION_RELEASE_RANGE_SQ) {
              return false;
            }

            // R3 follower_present (0.23.41): the player's own summon or
            // thrall near enough to target counts as an ally to buff or heal.
            // Before the hostility test: a faction test can call it hostile.
            const bool playerSide = IsPlayerSideActor(ally, player);
            if (playerSide && distSq <= TargetTracking::DETECTION_RANGE_SQ) {
              if (const auto commander = ally->GetCommandingActor(); commander && commander.get() == player) {
                playerSummonNear = true;
              }
            }

            // Now do the expensive checks (only for actors within max range).
            // The player's side is never hostile (core/TargetTracking.h).
            if (Core::Targets::CountsAsHostile(ally->IsHostileToActor(player), playerSide)) {
              return false;
            }

            // Apply tighter range for non-followers after hostility check
            bool isTeammate = ally->IsPlayerTeammate();
            RE::FormID allyFormID = ally->GetFormID();

            // Hysteresis: acquire at the detection range, hold to the release
            // range. The prune below uses the same wider radius, so the two
            // agree; relaxing only the prune would not help, because an ally
            // that stops being re-acquired stops refreshing lastSeenSec and
            // dies to LAST_SEEN_TIMEOUT three seconds later instead.
            const bool alreadyTracked = m_targets.Find(allyFormID) != nullptr;
            float maxRangeSq;
            if (isTeammate) {
              maxRangeSq = alreadyTracked ? TargetTracking::DETECTION_RELEASE_RANGE_SQ
                                          : TargetTracking::DETECTION_RANGE_SQ;
            } else {
              maxRangeSq = alreadyTracked ? TargetTracking::ALLY_RELEASE_RANGE_SQ
                                          : TargetTracking::ALLY_DETECTION_RANGE_SQ;
            }

            if (distSq > maxRangeSq) {
              return false;
            }

            if (m_processedAllies.contains(allyFormID)) {
              return false;
            }
            m_processedAllies.insert(allyFormID);

            // R3 ally_injured: a teammate down on one knee, and (0.24.32) how
            // much of their health they are missing -- read here, from the
            // actor, before the primary target (the follower in the
            // crosshair) is skipped and before the collection can refuse a
            // full house.
            if (isTeammate) {
              const auto* allyState = ally->AsActorState();
              const bool bleedout = allyState && allyState->IsBleedingOut();
              float missing = 0.0f;
              if (bleedout) {
                followerBleedout = true;
              }
              if (auto* av = ally->AsActorValueOwner()) {
                missing = Core::Needs::WoundFraction(av->GetActorValue(RE::ActorValue::kHealth),
                   ally->GetActorValueModifier(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth));
                followerHealthMissing = std::max(followerHealthMissing, missing);
              }
              // 0.24.37: one a heal for others can work on, for the
              // follower-heal override. Not undead: vanilla Heal Other and
              // Healing Hands do nothing on an undead target -- a vampire
              // follower, a thrall (/code-review #259). Classified only when
              // hurt, so a healthy party costs no keyword lookups.
              if ((bleedout || missing > 0.0f) && StateEvaluator{}.ClassifyActor(ally) != TargetType::Undead) {
                const float distance = std::sqrt(distSq);
                if (healableAllyCount < healableAllies.size()) {
                  healableAllies[healableAllyCount++] = { missing, bleedout, distance };
                }
                // Every one, past the list's cap too: a downed teammate at
                // your side, walked fifth, is still who the heal is for.
                if (Core::Gate::AllyNeedsHealInReach(bleedout, missing, distance, allyHealReach, allyDownWasOpen)) {
                  allyDownInReach = true;
                }
              }
            }

            if (allyFormID == primaryFormID) {
              return false;
            }

            // Build follower state
            TargetActorState followerState;
            followerState.actorFormID = allyFormID;
            followerState.source = TargetSource::NearbyAlly;
            followerState.lastSeenSec = nowSec;
            followerState.distanceToPlayerSq = distSq;
            followerState.isHostile = false;
            followerState.isDead = false;
            followerState.isFollower = isTeammate;

            // Vitals polling optimization for followers
            const auto* existingFollower = m_targets.Find(allyFormID);
            const bool withinFollowerVitalsRange = (followerState.isFollower && TargetVitalsPolling::ALWAYS_POLL_FOLLOWER_VITALS) ||
              (distSq <= TargetVitalsPolling::VITALS_POLL_DISTANCE_SQ);
            const bool needsFollowerVitalsPoll = !existingFollower ||
              (withinFollowerVitalsRange && existingFollower->NeedsVitalsPoll(gameTime, TargetVitalsPolling::SECONDARY_VITALS_INTERVAL_MS));

            if (needsFollowerVitalsPoll) {
              auto* allyValueOwner = ally->AsActorValueOwner();
              if (allyValueOwner) {
                float currentHealth = allyValueOwner->GetActorValue(RE::ActorValue::kHealth);
                float maxHealth = allyValueOwner->GetPermanentActorValue(RE::ActorValue::kHealth);
                if (maxHealth > 0.0f) {
                   followerState.vitals.health = std::clamp(currentHealth / maxHealth, 0.0f, 1.0f);
                   followerState.vitals.maxHealth = maxHealth;
                }

                float currentMagicka = allyValueOwner->GetActorValue(RE::ActorValue::kMagicka);
                float maxMagicka = allyValueOwner->GetPermanentActorValue(RE::ActorValue::kMagicka);
                if (maxMagicka > 0.0f) {
                   followerState.vitals.magicka = std::clamp(currentMagicka / maxMagicka, 0.0f, 1.0f);
                   followerState.vitals.maxMagicka = maxMagicka;
                }

                float currentStamina = allyValueOwner->GetActorValue(RE::ActorValue::kStamina);
                float maxStamina = allyValueOwner->GetPermanentActorValue(RE::ActorValue::kStamina);
                if (maxStamina > 0.0f) {
                   followerState.vitals.stamina = std::clamp(currentStamina / maxStamina, 0.0f, 1.0f);
                   followerState.vitals.maxStamina = maxStamina;
                }
              }
              followerState.lastVitalsPollTime = gameTime;
            } else {
              followerState.vitals = existingFollower->vitals;
              followerState.lastVitalsPollTime = existingFollower->lastVitalsPollTime;
            }

            // Opt 3: Cached actor type
            followerState.targetType = GetCachedActorType(ally);

            followerState.priority = TargetCollection::CalculatePriority(followerState);

            // Evict lowest-priority target if at capacity (skip if new ally is worse)
            if (!m_targets.Contains(allyFormID) && !m_targets.EvictIfFull(followerState.priority)) {
              return false;
            }
            m_targets.InsertOrUpdate(allyFormID, followerState);
            return true;
           };

           // Scan high process list only for allies.
           // Actors within DETECTION_RANGE (2048) / ALLY_DETECTION_RANGE (512) are
           // always in the high list. Middle lists add iteration cost in modded games
           // (hundreds of distant actors) with no practical benefit.
           for (auto& allyHandle : processLists->highActorHandles) {
            if (auto allyPtr = allyHandle.get()) {
              processAlly(allyPtr.get());
            }
           }
        }
      }

      // =========================================================================
      // UPDATE DISTANCES FOR STALE TARGETS (v0.6.12 fix)
      // =========================================================================
      {
        for (auto& target : m_targets.targets) {
           if (target.lastSeenSec == nowSec) {
            continue;
           }

           RE::Actor* actor = GetActorByFormID(target.actorFormID);
           if (!actor) continue;

           // 0.23.41: the scans skip a dead actor, so its entry was never
           // refreshed and stayed isDead = false -- a hostile killed off the
           // crosshair was counted alive until combat ended. Note the death
           // here; every count skips a dead entry, and the prune drops it 5 s
           // later (core/TargetTracking.h).
           const bool deadNow = actor->IsDead();
           if (deadNow != target.isDead) {
            const auto death = Core::Targets::NoteDeath(target.isDead, target.deadSinceSec, deadNow, nowSec);
            if (death.dead && target.isHostile) {
              logger::debug("[Targets] hostile {:08X} died: no longer counted"sv, target.actorFormID);
            }
            target.isDead = death.dead;
            target.deadSinceSec = death.deadSinceSec;
           }

           auto* actor3D = actor->Get3D();
           if (!actor3D) continue;

           if (!deadNow && !actor->IsDisabled() && !actor->IsDeleted()) {
            RE::NiPoint3 actorPos = actor->GetPosition();
            float dx = actorPos.x - playerPos.x;
            float dy = actorPos.y - playerPos.y;
            float dz = actorPos.z - playerPos.z;
            target.distanceToPlayerSq = dx * dx + dy * dy + dz * dz;
           }
        }
      }

      // Prune stale targets
      PruneStaleTargets(nowSec);

      // Sync primary target with targets map
      m_targets.SyncPrimaryTarget();

      // Recompute cached aggregates after all mutations
      m_targets.UpdateCachedCounts();

      // Publish enemy casting debounced, before the digest reads it, so a
      // caster pausing between spells neither re-scores nor flips the ward
      // weights (see StateDebounce::CASTING_EXIT). The hold bridges a caster's
      // PAUSES; with no hostile left there is nobody to pause, and holding
      // "casting" for 2 s would keep a ward surfaced over a dead mage
      // (/code-review on #142).
      if (m_targets.cachedEnemyCount == 0) {
        m_castingDebounce.Reset(false);
        m_targets.cachedAnyCasting = false;
      } else {
        std::optional<BoolDebouncer::Suppressed> dropped;
        m_targets.cachedAnyCasting = m_castingDebounce.Update(m_targets.cachedAnyCasting,
            BoolDebouncer::Clock::now(), StateDebounce::CASTING_ENTER, StateDebounce::CASTING_EXIT, &dropped);
        if (dropped) {
           logger::debug("[Debounce] enemy casting {} for {} ms, not published"sv,
             dropped->rawValue ? "on" : "off", dropped->lasted.count());
        }
      }

      // R3: what the needs read off the scoring target (the crosshair's
      // living hostile, else the closest one -- ScoringTargetType's pick) and
      // off the only hostile, if there is exactly one.
      {
        std::optional<TargetActorState> scoringTarget;
        if (m_targets.primary.has_value() && m_targets.primary->isHostile && !m_targets.primary->isDead) {
          scoringTarget = m_targets.primary;
          // Which rule put the primary there: the crosshair this poll, the
          // sticky memory of it, the closest-hostile fallback, or -- none of
          // them resolved an actor this poll -- a primary held from before
          // (not reached today: the primary is reset when none resolves).
          scoringPick.rule = crosshairHit ? "crosshair"
                           : crosshairOrStickyActor ? "sticky"
                           : primaryActor ? "closest"
                                          : "held";
        } else {
          scoringTarget = m_targets.GetClosestEnemy();
          scoringPick.rule = "closest";
        }
        if (scoringTarget) {
          // The same pick ScoringTargetType makes, so the [Target] line names
          // the type scoring reads.
          scoringPick.refID = scoringTarget->actorFormID;
          scoringPick.type = scoringTarget->targetType;
          scoringPick.hostile = scoringTarget->isHostile;
          auto* actor = GetActorByFormID(scoringTarget->actorFormID);
          // The actor's own flag too: a hostile's entry is not refreshed after
          // it dies, so the entry alone would show a corpse as dead=0.
          scoringPick.dead = scoringTarget->isDead || (actor && actor->IsDead());
          if (actor && actor->Get3D()) {
            scoringArcher = HoldsRanged(actor);
          }
        }
        RE::FormID sole = 0;
        float soleHealth = -1.0f;
        if (m_targets.cachedEnemyCount == 1) {
          for (const auto& t : m_targets.targets) {
            if (t.isHostile && !t.isDead) {
              sole = t.actorFormID;
              soleHealth = t.vitals.health;
              break;
            }
          }
        }
        soleTtk = m_soleHostileTtk.Update(sole, soleHealth, nowSec);
      }

      // 0.24.31: no_ally_aimed's pass for heals; 0.24.32: a badly hurt
      // standing teammate opens it too; 0.24.56: only one a heal can reach
      // (and work on), as the follower-heal override reads them, held a
      // margin past the reach once open (core/HardGates.h
      // AllyNeedsHealInReach). ally_injured, above, still reads every
      // teammate at any distance.
      m_targets.allyDown = allyDownInReach;
      m_targets.healableAllies = healableAllies;   // 0.24.37: the follower-heal override
      m_targets.healableAllyCount = healableAllyCount;


      // Change detection: compare lightweight digest against previous
      TargetDigest digest = ComputeTargetDigest();
      changed = !(digest == m_prevTargetDigest);
      m_prevTargetDigest = digest;
      // The count GameState's `Enemies:` bucket is made from, published for
      // the combat lock's no-enemy release (UpdateLoop -> SlotLocker).
      m_enemyCount.store(m_targets.GetEnemyCount(), std::memory_order_release);

      // [Actors] (0.23.39, logging only): the actors this poll tracks, while
      // a fight is on -- and on the poll that ends one, so the summary sees
      // it. No scan of its own: the list just built. `dead` is the actor's
      // own flag: the hostile scan stops refreshing an entry when its actor
      // dies, so the entry alone would never say so.
      m_actorObs.clear();
      if (m_combatDebounce.Value() || m_actorLog.InFight()) {
        for (const auto& t : m_targets.targets) {
          Core::ActorLog::Observation o;
          o.refID = t.actorFormID;
          o.hostile = t.isHostile;
          o.type = t.targetType;
          o.band = Core::ActorLog::BandOf(t.distanceToPlayerSq,
              DistanceThresholds::EVAL_MELEE_MAX_SQ, DistanceThresholds::EVAL_MID_MAX_SQ);
          const auto* actor = GetActorByFormID(t.actorFormID);
          o.dead = t.isDead || (actor && actor->IsDead());
          o.countedAlive = o.dead && !t.isDead && t.isHostile;
          m_actorObs.push_back(o);
        }
      }
      }

      // R3: publish the need readings. Families are HELD for the fight: the
      // union over every poll while the published combat flag is up, cleared
      // when it drops (a hostile dying mid-fight does not unset its family).
      // Not part of `changed`: the need sensors never open a skip gate.
      // 0.24.29: the element facets also take what the fight has shown the
      // player (Core::Needs::ElementsShown): a hostile seen casting fire,
      // frost or shock or holding it ready, or health lost to it, held the
      // same way.
      HostileSight::Request(std::move(hostileNeeds.sightRequest));
      const bool fighting = m_combatDebounce.Value();
      std::uint32_t shownNew = 0;
      UpdateNeedSensors([&](NeedSensorState& n) {
        if (hostileNeeds.castBits & 1) n.castFireAt = nowSec;
        if (hostileNeeds.castBits & 2) n.castFrostAt = nowSec;
        if (hostileNeeds.castBits & 4) n.castShockAt = nowSec;
        const std::uint32_t shown = fighting
            ? Core::Needs::ElementsShown(nowSec, { n.castFireAt, n.castFrostAt, n.castShockAt },
                                         { n.hurtFireAt, n.hurtFrostAt, n.hurtShockAt }, hostileNeeds.readyBits)
            : 0u;
        const std::uint32_t before = n.families;
        n.families = fighting ? (n.families | hostileNeeds.families | shown) : 0u;
        shownNew = shown & ~(before | hostileNeeds.families);
        n.hostileSummoned = hostileNeeds.summoned;
        n.targetArcher = scoringArcher;
        n.followerBleedout = followerBleedout;
        n.followerHealthMissing = followerHealthMissing;
        n.playerSummonNear = playerSummonNear;
        n.soleHostileTtk = soleTtk;
      });
      if (shownNew != 0) {
        using Core::Needs::Family;
        using Core::Needs::FamilyBit;
        logger::info("[Needs] Fight element held until combat ends:{}{}{} (seen ready, cast or hurt)"sv,
            (shownNew & FamilyBit(Family::ElementFire)) ? " fire" : "",
            (shownNew & FamilyBit(Family::ElementFrost)) ? " frost" : "",
            (shownNew & FamilyBit(Family::ElementShock)) ? " shock" : "");
      }

      LogTargetsAndActors(nowSec, fighting, scoringPick);

      return changed;
   }

   StateManager::TargetDigest StateManager::ComputeTargetDigest() const noexcept
   {
      TargetDigest digest;

      if (m_targets.primary.has_value()) {
      const auto& p = *m_targets.primary;
      digest.primaryFormID = p.actorFormID;
      // The type scoring sees, not the raw one: a townsperson under the
      // crosshair is None to GameState, so it must be None here too.
      digest.primaryTargetType = m_targets.ScoringTargetType();
      }

      // Outside the primary block: it is the closest hostile, not the primary.
      digest.closestEnemyDistance = m_targets.ClosestEnemyDistanceBucket();

      // Scoring consumes the ANY-hostile-casting aggregate (the legacy context
      // rules' ward weights, GameState::anyCasting) — a background caster must produce
      // a dirty signal even when the primary target is unchanged.
      digest.anyCasting = m_targets.cachedAnyCasting;
      digest.allyInCrosshair = m_targets.allyInCrosshair;   // 0.24.31: no_ally_aimed
      digest.allyDown = m_targets.allyDown;

      for (const auto& target : m_targets.targets) {
      if (target.isDead) continue;
      if (target.isHostile) {
        ++digest.enemyCount;
      } else {
        ++digest.allyCount;
        if (!digest.hasInjuredAlly && target.vitals.IsHealthLow()) {
           digest.hasInjuredAlly = true;
        }
      }
      }

      return digest;
   }

} // namespace Huginn::State
