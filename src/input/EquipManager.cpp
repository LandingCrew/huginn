#include "EquipManager.h"
#include "EquipSettings.h"
#include "Config.h"
#include "Globals.h"
#include "apparel/ApparelRegistry.h"
#include "core/PressGrace.h"
#include "learning/EquipSourceTracker.h"
#include "learning/PipelineStateCache.h"
#include "learning/SelectionTracker.h"
#include "slot/SlotAllocator.h"
#include "slot/Remembrance.h"
#include "slot/SlotLocker.h"
#include "state/HandModelProbe.h"
#include "util/InventoryUtil.h"
#include "telemetry/SoakMetrics.h"

// Windows GetObject macro interferes with RE::BGSDefaultObjectManager::GetObject
#ifdef GetObject
#undef GetObject
#endif

namespace Huginn::Input
{
   EquipManager& EquipManager::GetSingleton()
   {
      static EquipManager singleton;
      return singleton;
   }

   RE::BGSEquipSlot* EquipManager::GetEquipSlot(EquipHand /*hand*/, bool isLeftHand)
   {
      // Try BGSDefaultObjectManager first
      auto* defaultObjects = RE::BGSDefaultObjectManager::GetSingleton();
      if (defaultObjects) {
      auto slotType = isLeftHand
        ? RE::DEFAULT_OBJECT::kLeftHandEquip
        : RE::DEFAULT_OBJECT::kRightHandEquip;

      auto* slot = defaultObjects->GetObject<RE::BGSEquipSlot>(slotType);
      if (slot) {
        return slot;
      }
      }

      // Fallback: Look up by hardcoded FormID
      // Left hand: 0x00013F43, Right hand: 0x00013F42
      RE::FormID slotFormID = isLeftHand ? 0x00013F43 : 0x00013F42;
      auto* form = RE::TESForm::LookupByID(slotFormID);
      if (form) {
      auto* slot = form->As<RE::BGSEquipSlot>();
      if (slot) {
        logger::debug("[EquipManager] Using fallback FormID {:08X} for {} hand slot"sv,
           slotFormID, isLeftHand ? "left" : "right");
        return slot;
      }
      }

      logger::warn("[EquipManager] Failed to get {} hand equip slot (FormID {:08X})"sv,
      isLeftHand ? "left" : "right", slotFormID);
      return nullptr;
   }

   // Wheeler-Refined (c0kadam/Wheeler-Refined @ee3e51a, the fork whose API
   // Huginn talks to), after every spell or weapon equip from its wheel --
   // WheelItemSpell.cpp ActivateItemPrimary / ActivateItemSecondary,
   // WheelItemWeapon.cpp the same pair -- reads IsWeaponDrawn() BEFORE the
   // equip, equips, then calls DrawWeaponMagicHands(true) when it was drawn
   // ("Force re-draw to maintain combat flow during spell swap"). Mirrored
   // here, the same order, after the last equip of a press, with one
   // difference: "drawn" is the weapon state kDrawn exactly, read before the
   // equip. IsWeaponDrawn is also true in kWantToSheathe and kSheathing
   // (CommonLib ActorState.h), so Wheeler's test re-draws a player who is
   // putting the weapon away. Not mirrored:
   //   - its DrawWeaponMagicHands(false) when the player was NOT drawn.
   //     IsWeaponDrawn is false while drawing (kWantToDraw, kDrawing), so
   //     that call would sheathe a player halfway through drawing; and a
   //     sheathe while sheathed has nothing to fix. Not drawn, nothing is done.
   //   - its AutoDrawOnUse option (draw after every equip): not asked for.
   // Lights (WheelItemLight) are not redrawn there, nor here.
   // CommonLib-NG 3.7.0 calls the same vtable slot Wheeler hard-codes (0xA6
   // on SE/AE: Actor.cpp DrawWeaponMagicHands; Wheeler's ActorVirtualCompat.h
   // exists for CommonLib 6.7's shifted table, not ours).
   void EquipManager::RedrawIfWasDrawn(RE::PlayerCharacter* player, bool wasDrawn, const char* what)
   {
      if (!player || !wasDrawn || !EquipSettings::GetSingleton().RedrawAfterHandEquip()) {
      return;
      }
      // Both casters idle, or no redraw: a right-hand equip waits only for the
      // right hand, and a draw over a charge still held in the left would
      // cancel it the way the 00:38 swap did.
      const auto stateOf = [&](RE::MagicSystem::CastingSource source) -> std::uint32_t {
      const auto* caster = player->GetMagicCaster(source);
      return caster ? static_cast<std::uint32_t>(caster->state.get()) : 0;
      };
      const std::uint32_t right = stateOf(RE::MagicSystem::CastingSource::kRightHand);
      const std::uint32_t left = stateOf(RE::MagicSystem::CastingSource::kLeftHand);
      if (right != 0 || left != 0) {
      logger::debug("[EquipManager] No redraw after equipping '{}': a caster is not idle (right {}, left {})"sv,
         what ? what : "?", Core::CasterStateName(right), Core::CasterStateName(left));
      return;
      }
      player->DrawWeaponMagicHands(true);
      logger::debug("[EquipManager] Redrew the hands after equipping '{}' (drawn before the equip; bRedrawAfterHandEquip)"sv,
      what ? what : "?");
   }

   bool EquipManager::EquipSpellToHand(RE::SpellItem* spell, bool leftHand, bool redraw)
   {
      if (!spell) {
      logger::warn("[EquipManager] Cannot equip null spell"sv);
      return false;
      }

      auto* player = RE::PlayerCharacter::GetSingleton();
      if (!player) {
      logger::warn("[EquipManager] Player not found"sv);
      return false;
      }

      auto* equipManager = RE::ActorEquipManager::GetSingleton();
      if (!equipManager) {
      logger::warn("[EquipManager] ActorEquipManager not found"sv);
      return false;
      }

      // Get the appropriate equip slot
      auto* equipSlot = GetEquipSlot(EquipHand::Right, leftHand);
      if (!equipSlot) {
      logger::warn("[EquipManager] Could not get equip slot for {} hand"sv,
        leftHand ? "left" : "right");
      return false;
      }

      // Equip the spell (drawn read first: Wheeler's order, RedrawIfWasDrawn)
      const bool wasDrawn = player->AsActorState()->GetWeaponState() == RE::WEAPON_STATE::kDrawn;
      equipManager->EquipSpell(player, spell, equipSlot);
      if (redraw) {
      RedrawIfWasDrawn(player, wasDrawn, spell->GetName());
      }

      // Log the equip attempt - verification is unreliable due to async nature
      // The EquipSpell call itself is the source of truth for now
      logger::info("[EquipManager] Equipped '{}' to {} hand (FormID: {:08X})"sv,
      spell->GetName(), leftHand ? "left" : "right", spell->GetFormID());

      // Debug: Log what the game thinks is equipped (may be stale)
      auto* equippedSpell = leftHand
      ? player->GetActorRuntimeData().selectedSpells[RE::Actor::SlotTypes::kLeftHand]
      : player->GetActorRuntimeData().selectedSpells[RE::Actor::SlotTypes::kRightHand];

      if (equippedSpell) {
      logger::debug("[EquipManager] Current {} hand shows: '{}' (FormID: {:08X})"sv,
        leftHand ? "left" : "right", equippedSpell->GetName(), equippedSpell->GetFormID());
      } else {
      logger::debug("[EquipManager] Current {} hand shows: (nothing)"sv,
        leftHand ? "left" : "right");
      }

      return true;  // Trust the EquipSpell call succeeded
   }

   bool EquipManager::EquipScrollToHand(RE::ScrollItem* scroll, bool leftHand, bool redraw)
   {
      auto* player = RE::PlayerCharacter::GetSingleton();
      auto* equipManager = RE::ActorEquipManager::GetSingleton();
      auto* equipSlot = GetEquipSlot(EquipHand::Right, leftHand);
      if (!scroll || !player || !equipManager || !equipSlot) {
      logger::warn("[EquipManager] Cannot equip scroll (scroll/player/equip manager/slot missing)"sv);
      return false;
      }

      // A scroll is an inventory item, and it has to be equipped as one.
      // EquipSpell put it in the hand as if it were a SPELL: the first cast
      // used up that copy and the hand came up empty, so a stack of 45
      // throwing knives (LoreRim makes them scrolls) threw once per key
      // press, as did Powder of Burning (2026-09-27 22:24-22:28). Equipped
      // from the inventory the game re-arms the hand from the stack after
      // every cast, exactly as the inventory menu does.
      const bool wasDrawn = player->AsActorState()->GetWeaponState() == RE::WEAPON_STATE::kDrawn;
      equipManager->EquipObject(player, scroll, nullptr, 1, equipSlot);
      if (redraw) {
      RedrawIfWasDrawn(player, wasDrawn, scroll->GetName());
      }

      logger::info("[EquipManager] Equipped scroll '{}' to {} hand (FormID: {:08X})"sv,
      scroll->GetName(), leftHand ? "left" : "right", scroll->GetFormID());
      return true;
   }

   bool EquipManager::UsePotion(RE::FormID formID)
   {
      if (formID == 0) {
      logger::warn("[EquipManager] Cannot use potion with FormID 0"sv);
      return false;
      }

      auto* player = RE::PlayerCharacter::GetSingleton();
      if (!player) {
      logger::warn("[EquipManager] Player not found"sv);
      return false;
      }

      auto* equipManager = RE::ActorEquipManager::GetSingleton();
      if (!equipManager) {
      logger::warn("[EquipManager] ActorEquipManager not found"sv);
      return false;
      }

      // Look up the potion by FormID
      auto* form = RE::TESForm::LookupByID(formID);
      if (!form) {
      logger::warn("[EquipManager] Potion FormID {:08X} not found"sv, formID);
      return false;
      }

      auto* alchemyItem = form->As<RE::AlchemyItem>();
      if (!alchemyItem) {
      logger::warn("[EquipManager] FormID {:08X} is not an AlchemyItem"sv, formID);
      return false;
      }

      // Use the potion via EquipObject (for consumables, this "uses" them)
      equipManager->EquipObject(player, alchemyItem);

      logger::info("[EquipManager] Used potion '{}' (FormID: {:08X})"sv,
      alchemyItem->GetName(), formID);

      return true;
   }

   // Does the player still carry this object at all?
   //
   // Asked because a recommendation can outlive the thing it names: the weapon
   // registry reconciles on a 30 s timer and the widget keeps showing whatever
   // the last pipeline run published, so there is a window where a slot offers a
   // weapon already dropped, sold or stashed. ActorEquipManager does not refuse
   // one -- it takes the equipped weapon off, puts nothing in its place, and the
   // player swings an empty hand while the log reports a successful equip and
   // the learner books a reward for it. Seen 2026-09-19: a Blessed Iron Dagger
   // (000896F3) dropped at 22:10:35 was still pressable at 22:10:50.
   //
   // One filtered inventory walk, and only on the paths that have reason to
   // doubt the recommendation, so the cost lands on a keypress rather than a tick.
   static bool PlayerStillHolds(RE::PlayerCharacter* player, RE::TESBoundObject* object)
   {
      if (!player || !object) {
      return false;
      }
      const auto held = Util::GetInventorySafe(player,
      [object](RE::TESBoundObject& obj) { return std::addressof(obj) == object; });
      const auto it = held.find(object);
      return it != held.end() && it->second.first > 0;
   }

   bool EquipManager::EquipWeapon(RE::FormID formID, bool leftHand, uint16_t uniqueID,
                                  uint8_t handSwapAttempt, bool redraw, bool* retryOnGate)
   {
      if (formID == 0) {
      logger::warn("[EquipManager] Cannot equip weapon with FormID 0"sv);
      return false;
      }

      auto* player = RE::PlayerCharacter::GetSingleton();
      if (!player) {
      logger::warn("[EquipManager] Player not found"sv);
      return false;
      }

      auto* equipManager = RE::ActorEquipManager::GetSingleton();
      if (!equipManager) {
      logger::warn("[EquipManager] ActorEquipManager not found"sv);
      return false;
      }

      // Look up the weapon by FormID
      auto* form = RE::TESForm::LookupByID(formID);
      if (!form) {
      logger::warn("[EquipManager] Weapon FormID {:08X} not found"sv, formID);
      return false;
      }

      auto* weapon = form->As<RE::TESObjectWEAP>();
      if (!weapon) {
      logger::warn("[EquipManager] FormID {:08X} is not a weapon"sv, formID);
      return false;
      }

      // A weapon that declares a slot which is not a hand must keep it: a bow
      // or a 2H melee declares BothHands, and forcing a hand slot onto one
      // makes EquipObject silently no-op — no TESEquipEvent, nothing rendered,
      // the hotkey just looks dead. That is the case 5c67e70 fixed and it still
      // holds.
      //
      // What that fix got wrong is the other half. It assumed a one-handed
      // weapon declares EitherHand, so anything else must be the weapon knowing
      // better. Vanilla 1H weapons declare RightHand (0x13F42) instead, so the
      // guard adopted the weapon's slot and discarded the hand the CALLER asked
      // for: double-tap logged "equip left hand ONLY" and then put the sword in
      // the right hand, for every one-handed weapon in the game.
      //
      // So: every hand slot means "the caller picks", and none of them may win
      // over leftHand. Only a non-hand slot is the weapon's own business.
      constexpr RE::FormID kRightHandSlot  = 0x00013F42;
      constexpr RE::FormID kLeftHandSlot   = 0x00013F43;
      constexpr RE::FormID kEitherHandSlot = 0x00013F44;
      auto* equipSlot = GetEquipSlot(EquipHand::Right, leftHand);
      bool callerPicksHand = true;
      if (auto* declared = weapon->equipSlot; declared) {
      const auto declaredID = declared->GetFormID();
      if (declaredID != kRightHandSlot && declaredID != kLeftHandSlot &&
        declaredID != kEitherHandSlot) {
        equipSlot = declared;
        callerPicksHand = false;
      }
      }

      // One physical item cannot be in both hands, and asking for it anyway
      // duplicates it. EquipObject resolves a null ExtraDataList itself, and
      // the only entry it can find here is the one already marked worn by the
      // other hand — so rather than move it, the engine splits the stack and
      // the player watches their single wand become two. A real duplication
      // bug: the copy persists in the save.
      //
      // Take it off the other hand first. That leaves exactly one unworn entry
      // for the equip below to move, which is the case EquipObject handles
      // correctly. Only meaningful when WE are choosing the hand — a BothHands
      // weapon occupies both by definition and must not be disturbed.
      if (callerPicksHand) {
      if (auto* otherHand = player->GetEquippedObject(!leftHand);
        otherHand && otherHand->GetFormID() == formID) {
        logger::debug("[EquipManager] '{}' is in the {} hand — taking it off before the swap"sv,
           weapon->GetName(), leftHand ? "right" : "left");
        equipManager->UnequipObject(player, weapon, nullptr, 1,
           GetEquipSlot(EquipHand::Right, !leftHand));

        // The unequip is QUEUED, not applied. Equipping in the same call ran
        // against a stack the engine still had marked worn, and the equip was
        // simply lost: the player pressed once, both hands ended up empty, and
        // an identical second press worked. Observed 2026-09-19 every time this
        // branch ran -- 22:37:43.412 and 22:37:55.728 equipped with no readback
        // at all, and 22:38:02.147 read the hand back as 'Flames', the spell the
        // mace should have replaced, which then took a -3.0 misclick penalty for
        // a choice the player never made.
        //
        // So let the frame end. Re-entering EquipWeapon next frame is the whole
        // fix: by then the other hand is empty, this branch does not run, and
        // the ordinary path equips the stack it was always going to.
        // One frame is usually enough, and once in a 48-minute soak it was not:
        // an Orcish Dagger was still worn on the retry (2026-09-20 22:0x) and
        // took the inline path, which is the path that loses the equip. So wait
        // a second frame before falling back. Later frames are only ever reached
        // when the weapon is still in the other hand, so this costs nothing in
        // the normal case.
        if (handSwapAttempt + 1 < kMaxHandSwapAttempts) {
           // From the hand equip gate (0.24.26): the gate re-parks this for
           // the next frame, so the retry runs on the main thread like the
           // first attempt, rather than in an SKSE task.
           if (retryOnGate) {
              *retryOnGate = true;
              if (handSwapAttempt > 0) {
                 logger::debug("[EquipManager] '{}' still in the {} hand after {} frame(s) — "
                   "waiting one more"sv, weapon->GetName(), leftHand ? "right" : "left",
                   handSwapAttempt + 1);
              }
              return true;
           }
           if (auto* task = SKSE::GetTaskInterface()) {
              const uint8_t nextAttempt = static_cast<uint8_t>(handSwapAttempt + 1);
              task->AddTask([formID, leftHand, uniqueID, nextAttempt]() {
                 EquipManager::GetSingleton().EquipWeapon(
                    formID, leftHand, uniqueID, nextAttempt);
              });
              if (handSwapAttempt > 0) {
                 logger::debug("[EquipManager] '{}' still in the {} hand after {} frame(s) — "
                   "waiting one more"sv, weapon->GetName(), leftHand ? "right" : "left",
                   handSwapAttempt + 1);
              }
              return true;
           }
           logger::warn("[EquipManager] No task interface for the hand swap of '{}' — "
             "equipping inline, which the engine may drop"sv, weapon->GetName());
        } else {
           // Out of frames. Equip inline rather than bounce the retry forever;
           // one dropped press beats a loop. If this line shows up more than
           // rarely, the answer is not a third frame -- it is that something
           // else is holding the stack worn, and this is the wrong fix.
           logger::warn("[EquipManager] '{}' is STILL in the {} hand after {} frames — "
             "equipping inline"sv, weapon->GetName(), leftHand ? "right" : "left",
             kMaxHandSwapAttempts);
        }
      }
      }

      // Resolve the SPECIFIC stack the widget offered, exactly as EquipApparel
      // does. A player who carries a tempered Iron Dagger and a plain one has
      // two registry entries and the recommendation is about one of them; with
      // only the form to go on, EquipObject draws whichever it finds first and
      // the widget's promise quietly does not hold.
      //
      // uniqueID == 0 means the recommendation was not about a particular
      // instance (plain stock, or a stack the game never assigned one), and the
      // engine's own choice is then the right one.
      RE::ExtraDataList* sourceInstance = nullptr;
      if (uniqueID != 0) {
      auto* invChanges = player->GetInventoryChanges();
      if (invChanges && invChanges->entryList) {
        for (auto* entry : *invChanges->entryList) {
           if (!entry || entry->object != weapon || !entry->extraLists) continue;
           for (auto* extraList : *entry->extraLists) {
              if (!extraList) continue;
              auto* extraUnique = extraList->GetByType<RE::ExtraUniqueID>();
              if (extraUnique && extraUnique->uniqueID == uniqueID) {
                 sourceInstance = extraList;
                 break;
              }
           }
           if (sourceInstance) break;
        }
      }

      if (!sourceInstance) {
        // Not fatal: the stack may have been dropped, sold or re-tempered since
        // the pipeline last ran. Equipping the base form is closer to what the
        // player asked for than doing nothing, but say so -- a run of these
        // means the registry and the inventory have drifted.
        logger::debug("[EquipManager] No stack with uniqueID {} for '{}' ({:08X}); "
          "falling back to the base form"sv, uniqueID, weapon->GetName(), formID);
      }
      }

      // A uniqueID miss is NOT evidence that the weapon is gone -- it fires for a
      // stack still in the pack that was re-tempered, restacked or never had an
      // ExtraUniqueID, and the base form is the right thing to equip there. Only
      // "no stack of this form at all" is fatal, so the walk happens only on the
      // path that already failed to resolve an instance.
      if (!sourceInstance && !PlayerStillHolds(player, weapon)) {
      logger::warn("[EquipManager] '{}' ({:08X}) is not in the player's inventory - "
        "equip refused (stale recommendation)"sv, weapon->GetName(), formID);

      // Clear the lock and force one recompute, so the ghost stops being
      // displayed rather than merely refusing every press. MarkPageDirty is not
      // optional here: clearing a lock through OnItemUsed sets remainingMs to 0
      // without letting it DECAY through 0, so SlotLocker::Update reports no
      // lapse, and the skip gate reads the state hash, which inventory is not
      // part of. Nothing else in this scenario would run the pipeline again.
      // Form-wide (uniqueID 0): nothing of this form is left, so no slot naming
      // any stack of it can be honoured.
      Slot::SlotLocker::GetSingleton().OnItemUsed(formID, 0, /*respectActivationLock=*/false);
      Slot::SlotAllocator::GetSingleton().MarkPageDirty();

      // The recompute only helps if the REGISTRY has also let go -- it is what
      // candidates are generated from -- so ask for a reconcile when a record of
      // this form is still there, and only then. Priming unconditionally would
      // buy a 20-40 ms inventory walk per update tick from a player pressing a
      // dead slot repeatedly, for a pass with nothing left to find. The visit is
      // in-memory under the registry's own lock; it walks no inventory.
      bool registryStillListsIt = false;
      if (g_weaponRegistry) {
      g_weaponRegistry->ForEachWeapon([&](const Weapon::InventoryWeapon& tracked) {
        if (tracked.data.formID == formID) {
           registryStillListsIt = true;
           return false;  // found one; stop the visit
        }
        return true;
      });
      }
      if (registryStillListsIt) {
      g_registryTimers.weaponReconcile.Reset(
        std::chrono::steady_clock::now() - std::chrono::milliseconds(
           static_cast<int64_t>(Config::WEAPON_RECONCILE_INTERVAL_MS)));
      }
      return false;
      }

      // The form is still here but the named stack is not: the player asked for
      // the tempered Iron Dagger and is about to get the plain one. Equipping it
      // is still the better answer than a dead keypress -- they asked for a
      // dagger and the learner is keyed on the form either way -- but the slot
      // is now naming something that does not exist, so correct it in the same
      // breath rather than leaving the widget to repeat the offer.
      //
      // Only this stack's lock goes: the copy in hand is a different stack of
      // the same form and has every right to its own slot.
      if (!sourceInstance && uniqueID != 0) {
      logger::info("[EquipManager] Stack uid{} of '{}' ({:08X}) is gone; equipping another "
        "copy and refreshing the slot"sv, uniqueID, weapon->GetName(), formID);

      Slot::SlotLocker::GetSingleton().OnItemUsed(formID, uniqueID, /*respectActivationLock=*/false);
      Slot::SlotAllocator::GetSingleton().MarkPageDirty();

      // And let the registry drop the record, but only while it still has one:
      // an unconditional prime buys a 20-40 ms inventory walk per update tick
      // from a player pressing a slot whose stack the registry already forgot.
      if (g_weaponRegistry && g_weaponRegistry->GetWeapon(formID, uniqueID)) {
        g_registryTimers.weaponReconcile.Reset(
           std::chrono::steady_clock::now() - std::chrono::milliseconds(
            static_cast<int64_t>(Config::WEAPON_RECONCILE_INTERVAL_MS)));
      }
      }

      // Equip the weapon (drawn read first: Wheeler's order, RedrawIfWasDrawn)
      const bool wasDrawn = player->AsActorState()->GetWeaponState() == RE::WEAPON_STATE::kDrawn;
      equipManager->EquipObject(player, weapon, sourceInstance, 1, equipSlot);
      if (redraw) {
      RedrawIfWasDrawn(player, wasDrawn, weapon->GetName());
      }

      logger::info("[EquipManager] Equipped weapon '{}' to {} hand (FormID: {:08X}/uid{}, slot {:08X})"sv,
      weapon->GetName(), leftHand ? "left" : "right", formID, uniqueID,
      equipSlot ? equipSlot->GetFormID() : 0);

      // Debug: what the engine put in hand (may lag the async equip)
      if (auto* held = player->GetEquippedObject(leftHand)) {
      logger::debug("[EquipManager] {} hand now shows: '{}' ({:08X})"sv,
        leftHand ? "Left" : "Right", held->GetName(), held->GetFormID());
      }

      return true;
   }

   bool EquipManager::EquipApparel(RE::FormID formID, uint16_t uniqueID)
   {
      if (formID == 0) {
      logger::warn("[EquipManager] Cannot equip apparel with FormID 0"sv);
      return false;
      }

      auto* player = RE::PlayerCharacter::GetSingleton();
      if (!player) {
      logger::warn("[EquipManager] Player not found"sv);
      return false;
      }

      auto* equipManager = RE::ActorEquipManager::GetSingleton();
      if (!equipManager) {
      logger::warn("[EquipManager] ActorEquipManager not found"sv);
      return false;
      }

      auto* form = RE::TESForm::LookupByID(formID);
      if (!form) {
      logger::warn("[EquipManager] Apparel FormID {:08X} not found"sv, formID);
      return false;
      }

      auto* armor = form->As<RE::TESObjectARMO>();
      if (!armor) {
      logger::warn("[EquipManager] FormID {:08X} is not apparel"sv, formID);
      return false;
      }

      // Resolve the SPECIFIC inventory stack the widget offered, the same way
      // UseSoulGem resolves the gem instance it was scored on. Two rings the
      // player enchanted themselves share a base form, and passing only the form
      // lets the engine pick whichever stack it likes: press the hotkey on
      // "Fortify Alchemy ring" and end up wearing the plain Gold Ring, with no
      // feedback that anything went wrong. uniqueID is exactly what the registry
      // keys on to keep those two apart, so it has to reach the equip.
      //
      // uniqueID == 0 means the recommendation was not about a particular
      // instance (unenchanted stock, or a game that never assigned one), and the
      // engine's own choice is then the right one.
      RE::ExtraDataList* sourceInstance = nullptr;
      if (uniqueID != 0) {
      auto* invChanges = player->GetInventoryChanges();
      if (invChanges && invChanges->entryList) {
        for (auto* entry : *invChanges->entryList) {
           if (!entry || entry->object != armor || !entry->extraLists) continue;
           for (auto* extraList : *entry->extraLists) {
              if (!extraList) continue;
              auto* extraUnique = extraList->GetByType<RE::ExtraUniqueID>();
              if (extraUnique && extraUnique->uniqueID == uniqueID) {
                 sourceInstance = extraList;
                 break;
              }
           }
           if (sourceInstance) break;
        }
      }

      if (!sourceInstance) {
        // Not fatal: the stack may have been dropped or sold since the pipeline
        // last ran. Equipping the base form is still closer to what the player
        // asked for than doing nothing, but say so -- a run of these means the
        // registry and the inventory have drifted.
        logger::debug("[EquipManager] No stack with uniqueID {} for '{}' ({:08X}); "
          "falling back to the base form"sv, uniqueID, armor->GetName(), formID);
      }
      }

      // No equipSlot argument, unlike EquipWeapon. Armor declares its own biped
      // slots on the form and the engine resolves them; passing a hand slot here
      // is what makes EquipObject silently no-op.
      //
      // Whatever already occupies those slots is unequipped by the game as a
      // side effect. That is the intended behaviour for a fortify swap; what
      // skill gear displaced is offered back later (core/GearPutBack.h).
      equipManager->EquipObject(player, armor, sourceInstance);

      logger::info("[EquipManager] Equipped apparel '{}' (FormID: {:08X}, uniqueID: {})"sv,
      armor->GetName(), formID, uniqueID);

      // The registry learns the piece is on from the TESEquipEvent this equip
      // fires (ApparelWornListener), as it does for every other equip.

      return true;
   }

   bool EquipManager::EquipTorch(RE::FormID formID)
   {
      auto* player = RE::PlayerCharacter::GetSingleton();
      auto* equipManager = RE::ActorEquipManager::GetSingleton();
      auto* light = formID ? RE::TESForm::LookupByID<RE::TESObjectLIGH>(formID) : nullptr;
      if (!player || !equipManager || !light) {
      logger::warn("[EquipManager] Cannot equip torch {:08X}"sv, formID);
      return false;
      }
      // The last scan's count, not InventoryChanges::GetItemCount (which can
      // crash around a load). A torch that has since left the pack must not be
      // "equipped" into an empty hand.
      if (!g_itemRegistry || g_itemRegistry->GetTorchCount(formID) <= 0) {
      logger::debug("[EquipManager] Torch {:08X} is no longer carried"sv, formID);
      return false;
      }

      // Left hand, always: a torch has no right-hand use. Whatever was there --
      // a shield, a spell, an off-hand weapon -- is unequipped by the game, as
      // when the player does it from the menu. Remembrance holds a displaced
      // spell or weapon; a shield is not a candidate and is not held.
      equipManager->EquipObject(player, light, nullptr, 1, GetEquipSlot(EquipHand::Left, true));
      logger::info("[EquipManager] Equipped torch '{}' (FormID: {:08X})"sv, light->GetName(), formID);
      return true;
   }

   bool EquipManager::EquipAmmo(RE::FormID formID)
   {
      if (formID == 0) {
      logger::warn("[EquipManager] Cannot equip ammo with FormID 0"sv);
      return false;
      }

      auto* player = RE::PlayerCharacter::GetSingleton();
      if (!player) {
      logger::warn("[EquipManager] Player not found"sv);
      return false;
      }

      auto* equipManager = RE::ActorEquipManager::GetSingleton();
      if (!equipManager) {
      logger::warn("[EquipManager] ActorEquipManager not found"sv);
      return false;
      }

      auto* form = RE::TESForm::LookupByID(formID);
      if (!form) {
      logger::warn("[EquipManager] Ammo FormID {:08X} not found"sv, formID);
      return false;
      }

      auto* ammo = form->As<RE::TESAmmo>();
      if (!ammo) {
      logger::warn("[EquipManager] FormID {:08X} is not ammo"sv, formID);
      return false;
      }

      // Same stale-recommendation guard as EquipWeapon, for the same reason: a
      // quiver can empty between pipeline runs. Unconditional here because ammo
      // is named by form alone -- there is no instance resolution to fall back
      // from, so nothing else would have caught it.
      if (!PlayerStillHolds(player, ammo)) {
      logger::warn("[EquipManager] '{}' ({:08X}) is not in the player's inventory - "
        "equip refused (stale recommendation)"sv, ammo->GetName(), formID);
      // Same pairing as EquipWeapon, and needed for the same reason -- a cleared
      // lock is not a lapse, so without this the empty quiver keeps its slot and
      // every press refuses again. No reconcile prime: RefreshCharges zeroes the
      // count twice a second and the affordability filter drops it from
      // candidates, so one forced run is all this needs.
      Slot::SlotLocker::GetSingleton().OnItemUsed(formID, 0, /*respectActivationLock=*/false);
      Slot::SlotAllocator::GetSingleton().MarkPageDirty();
      return false;
      }

      equipManager->EquipObject(player, ammo);

      logger::info("[EquipManager] Equipped ammo '{}' (FormID: {:08X})"sv,
      ammo->GetName(), formID);

      return true;
   }

   bool EquipManager::UseSoulGem(RE::FormID formID)
   {
      if (formID == 0) {
         logger::warn("[EquipManager] Cannot use soul gem with FormID 0"sv);
         return false;
      }

      auto* player = RE::PlayerCharacter::GetSingleton();
      if (!player) {
         logger::warn("[EquipManager] Player not found"sv);
         return false;
      }

      // Look up the soul gem
      auto* form = RE::TESForm::LookupByID(formID);
      if (!form) {
         logger::warn("[EquipManager] Soul gem FormID {:08X} not found"sv, formID);
         return false;
      }

      auto* soulGem = form->As<RE::TESSoulGem>();
      if (!soulGem) {
         logger::warn("[EquipManager] FormID {:08X} is not a soul gem"sv, formID);
         return false;
      }

      // Resolve the soul actually held, and the INSTANCE holding it.
      //
      // The base form only carries a soul for vendor/loot gems, which ship as
      // their own filled FormID (SoulGemPettyFilled). A gem the player filled
      // with Soul Trap is the EMPTY base form plus a per-instance ExtraSoul, so
      // reading the base form alone reports kNone and this function bailed —
      // the slot rendered, the hotkey did nothing, and no reward ever reached
      // the learner. Every gem the player earned themselves was a dead tile.
      //
      // The instance also decides what happens to the gem afterwards — see the
      // spend-or-empty branch below.
      auto soulLevel = soulGem->GetContainedSoul();
      RE::ExtraDataList* sourceInstance = nullptr;

      if (soulLevel == RE::SOUL_LEVEL::kNone) {
         auto* invChanges = player->GetInventoryChanges();
         if (invChanges && invChanges->entryList) {
            for (auto* entry : *invChanges->entryList) {
               if (!entry || entry->object != soulGem || !entry->extraLists) continue;
               for (auto* extraList : *entry->extraLists) {
                  if (!extraList) continue;
                  auto* extraSoul = extraList->GetByType<RE::ExtraSoul>();
                  if (!extraSoul) continue;
                  // Best instance in the stack — matches the ranking magnitude
                  // ItemRegistry stores (max soul across the stack), so the gem
                  // returns the charge it was scored on.
                  if (extraSoul->GetContainedSoul() > soulLevel) {
                     soulLevel = extraSoul->GetContainedSoul();
                     sourceInstance = extraList;
                  }
               }
            }
         }
      }

      if (soulLevel == RE::SOUL_LEVEL::kNone) {
         logger::debug("[EquipManager] Soul gem '{}' is empty"sv, soulGem->GetName());
         return false;
      }

      // Where the soul lives decides whether the gem is spent or emptied.
      //
      // Trapping a soul into an ordinary gem CONVERTS it: SoulGemPetty becomes
      // SoulGemPettyFilled, a different form, which is what NAM0 exists for. So
      // an ordinary filled gem always carries its soul on the base form, and
      // spending it means removing the item.
      //
      // A gem still wearing the empty base form with a per-instance ExtraSoul
      // is one the game declined to convert — which is what a reusable gem is.
      // Those are emptied, not destroyed.
      //
      // This replaces a guess that `linkedSoulGem == soulGem` marks reusability.
      // It does not: The Black Star failed that test in-game on 2026-08-12 and
      // was consumed — a unique quest item destroyed by a keypress. The soul's
      // location is observable rather than inferred, and it fails safe: an
      // exotic gem misread this way survives with its soul spent, which is a
      // bookkeeping error, not a lost item.
      const bool isReusable = (sourceInstance != nullptr);

      // The record's own linkage, logged rather than trusted — the vanilla
      // meaning of NAM0 for reusable gems is not what it appeared to be, and
      // this is the evidence needed to revisit it.
      logger::debug("[EquipManager] '{}' soul={} source={} linked={:08X}"sv,
         soulGem->GetName(), static_cast<int>(soulLevel),
         sourceInstance ? "instance" : "baseform",
         soulGem->linkedSoulGem ? soulGem->linkedSoulGem->GetFormID() : 0);

      // LIMITATION: Vanilla engine constants — not exposed as GMSTs, so mods that
      // alter soul gem charge/XP values via SKSE or script will diverge from these.
      float chargeValue = 0.0f;
      float expValue = 0.0f;
      switch (soulLevel) {
         case RE::SOUL_LEVEL::kPetty:   chargeValue = 250.0f;  expValue = 1.0f;  break;
         case RE::SOUL_LEVEL::kLesser:  chargeValue = 500.0f;  expValue = 1.5f;  break;
         case RE::SOUL_LEVEL::kCommon:  chargeValue = 1000.0f; expValue = 2.0f;  break;
         case RE::SOUL_LEVEL::kGreater: chargeValue = 1500.0f; expValue = 3.0f;  break;
         case RE::SOUL_LEVEL::kGrand:   chargeValue = 3000.0f; expValue = 5.0f;  break;
         default:                       chargeValue = 250.0f;  expValue = 1.0f;  break;
      }

      // Find the enchanted weapon to recharge (right hand first, then left)
      // Helper: check if a hand holds an enchanted weapon (including staves)
      auto* rightHand = player->GetEquippedObject(false);
      auto* leftHand = player->GetEquippedObject(true);

      auto tryHand = [player](RE::TESForm* hand, RE::ActorValue av, bool leftHand)
         -> std::optional<std::pair<RE::ActorValue, float>> {
         if (!hand) return std::nullopt;
         auto* weapon = hand->As<RE::TESObjectWEAP>();
         auto* enchantable = weapon ? weapon->As<RE::TESEnchantableForm>() : nullptr;
         if (enchantable && (enchantable->formEnchanting ||
             weapon->GetWeaponType() == RE::WEAPON_TYPE::kStaff)) {
            float max = static_cast<float>(enchantable->amountofEnchantment);
            if (max > 0.0f) return std::make_pair(av, max);
         }
         // A weapon the player enchanted: the capacity is on the worn stack.
         if (weapon) {
            const float max = Util::WornEnchantmentCapacity(player, leftHand);
            if (max > 0.0f) return std::make_pair(av, max);
         }
         return std::nullopt;
      };

      // Try right hand first, then left — also fall through if right hand is already full
      RE::ActorValue chargeAV = RE::ActorValue::kNone;
      float maxCharge = 0.0f;
      float currentCharge = 0.0f;
      float restoreAmount = 0.0f;
      const RE::TESForm* chargedForm = nullptr;   // for the log line: which weapon, which hand
      bool chargedLeft = false;

      for (auto [hand, av, isLeft] : {
         std::tuple{rightHand, RE::ActorValue::kRightItemCharge, false},
         std::tuple{leftHand, RE::ActorValue::kLeftItemCharge, true}
      }) {
         if (auto result = tryHand(hand, av, isLeft)) {
            float cur = player->AsActorValueOwner()->GetActorValue(result->first);
            float restore = std::min(chargeValue, result->second - cur);
            if (restore > 0.0f) {
               chargeAV = result->first;
               maxCharge = result->second;
               currentCharge = cur;
               restoreAmount = restore;
               chargedForm = hand;
               chargedLeft = isLeft;
               break;
            }
         }
      }

      if (chargeAV == RE::ActorValue::kNone || restoreAmount <= 0.0f) {
         logger::debug("[EquipManager] No enchanted weapon needs recharging"sv);
         return false;
      }

      // Apply the charge
      player->AsActorValueOwner()->ModActorValue(chargeAV, restoreAmount);

      // Empty the instance, or spend the item. RemoveItem is only ever reached
      // with sourceInstance == nullptr — the base form is the filled variant,
      // so any instance of it is the right one to take.
      if (isReusable) {
         if (auto* extraSoul = sourceInstance->GetByType<RE::ExtraSoul>()) {
            extraSoul->soul = RE::SOUL_LEVEL::kNone;
         }
      } else {
         player->RemoveItem(soulGem, 1, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
      }

      // Award enchanting XP
      player->AddSkillExperience(RE::ActorValue::kEnchanting, expValue);

      // Names the weapon and hand: a staff in one hand and a sword in the
      // other made "Recharged weapon" ambiguous in a test (2026-10-04 20:13).
      logger::info("[EquipManager] Recharged '{}' ({} hand) with '{}' ({} soul, {}, +{:.0f} charge, {:.0f}/{:.0f})"sv,
         chargedForm && chargedForm->GetName() ? chargedForm->GetName() : "?",
         chargedLeft ? "left" : "right",
         soulGem->GetName(), static_cast<int>(soulLevel),
         isReusable ? "emptied" : "consumed",
         restoreAmount, currentCharge + restoreAmount, maxCharge);

      return true;
   }

   namespace
   {
      // The same item for the press grace: emptiness, form and stack. A name
      // or confidence refresh on the same item is not a change.
      [[nodiscard]] bool SameSlotItem(const UI::SlotContent& a, const UI::SlotContent& b) noexcept
      {
         const bool aNone = a.IsEmpty() || a.IsNoMatch();
         const bool bNone = b.IsEmpty() || b.IsNoMatch();
         if (aNone || bNone) {
            return aNone == bNone;
         }
         return a.formID == b.formID && a.uniqueID == b.uniqueID;
      }

      [[nodiscard]] double SteadyMs(std::chrono::steady_clock::time_point t) noexcept
      {
         return std::chrono::duration<double, std::milli>(t.time_since_epoch()).count();
      }
   }

   void EquipManager::SetSlotContent(size_t page, size_t index, const UI::SlotContent& content)
   {
      if (index >= MAX_SLOTS) {
         return;
      }
      const auto now = std::chrono::steady_clock::now();
      std::unique_lock lock(m_slotMutex);

      // A different page: every key is about to be refilled by the player's
      // own page switch. None of that is a change under their finger, and
      // their presses on the old page say nothing about the new one.
      if (page != m_contentPage) {
         m_contentPage = page;
         for (auto& h : m_history) {
            h = SlotHistory{};
         }
      }

      auto& h = m_history[index];
      auto& current = m_slotContents[index];
      if (h.pageFresh) {
         h.pageFresh = false;
         h.shownSince = now;
      } else if (!SameSlotItem(current, content)) {
         h.previous = current;
         h.previousSince = h.shownSince;
         h.changedAt = now;
         h.hasChange = true;
         h.shownSince = now;
      }
      current = content;
   }

   void EquipManager::NoteSlotAction(size_t slotIndex, std::chrono::steady_clock::time_point when)
   {
      if (slotIndex >= MAX_SLOTS) {
         return;
      }
      std::unique_lock lock(m_slotMutex);
      m_history[slotIndex].hasLastAction = true;
      m_history[slotIndex].lastAction = when;
   }

   bool EquipManager::StillUsable(const UI::SlotContent& content)
   {
      if (content.IsEmpty() || content.IsNoMatch() || content.formID == 0) {
         return false;
      }
      // The normal path's rules: the item must have been an eligible candidate
      // on the last pipeline run -- generated and past CandidateFilters, so
      // owned or known, affordable under the uncastable-spell policy, not
      // equipped, off cooldown.
      if (!Learning::PipelineStateCache::GetSingleton().IsEligible(content.formID, content.uniqueID)) {
         return false;
      }
      // And an inventory item must still be carried NOW: the run above can be
      // a few ticks old, and a potion drunk since would make the press a dud.
      auto* form = RE::TESForm::LookupByID(content.formID);
      if (!form) {
         return false;
      }
      if (form->Is(RE::FormType::Spell)) {
         return true;   // a known spell; eligibility covered affordability
      }
      auto* player = RE::PlayerCharacter::GetSingleton();
      auto* bound = form->As<RE::TESBoundObject>();
      return player && bound && Util::GetItemCountSafe(player, bound) > 0;
   }

   std::optional<UI::SlotContent> EquipManager::ResolvePressGrace(size_t slotIndex,
      const UI::SlotContent& shown, std::chrono::steady_clock::time_point pressedAt) const
   {
      const float graceMs = Slot::SlotSettings::GetSingleton().PressGraceMs();
      if (!(graceMs > 0.0f) || slotIndex >= MAX_SLOTS) {
         return std::nullopt;
      }

      SlotHistory h;
      size_t page = 0;
      {
         std::shared_lock lock(m_slotMutex);
         h = m_history[slotIndex];
         page = m_contentPage;
      }

      Core::PressGraceInput in;
      in.graceMs = graceMs;
      in.pressMs = SteadyMs(pressedAt);
      in.hasChange = h.hasChange;
      in.changedAtMs = SteadyMs(h.changedAt);
      in.previousSinceMs = SteadyMs(h.previousSince);
      in.previousEmpty = h.previous.IsEmpty() || h.previous.IsNoMatch() || h.previous.formID == 0;
      in.previousSameItem = SameSlotItem(h.previous, shown);
      in.hasLastAction = h.hasLastAction;
      in.lastActionMs = SteadyMs(h.lastAction);
      // Asked last, and only when it decides the press: the usability check
      // walks the inventory.
      in.previousUsable = true;
      in.shownIsOverride = shown.isOverride;
      auto decision = Core::DecidePressGrace(in);
      if (!decision.usePrevious) {
         return std::nullopt;
      }
      const double sinceChangeMs = SteadyMs(std::chrono::steady_clock::now()) - in.changedAtMs;
      if (!StillUsable(h.previous)) {
         logger::debug("[Grace] Page {} slot {}: pressed '{}', shown {:.0f}ms ago; previous '{}' is no longer usable, using what is shown"sv,
            page, slotIndex, shown.name, sinceChangeMs, h.previous.name);
         return std::nullopt;
      }
      logger::info("[Grace] Page {} slot {}: pressed '{}', shown {:.0f}ms ago; using previous '{}' ({} {:.0f}ms {} the key went down)"sv,
         page, slotIndex, shown.name, sinceChangeMs, h.previous.name,
         decision.shownForMs < 0.0 ? "changed" : "it had been up",
         decision.shownForMs < 0.0 ? -decision.shownForMs : decision.shownForMs,
         decision.shownForMs < 0.0 ? "after" : "when");
      return h.previous;
   }

   UI::SlotContent EquipManager::GetSlotContent(size_t index) const
   {
      if (index >= MAX_SLOTS) return {};
      std::shared_lock lock(m_slotMutex);
      return m_slotContents[index];
   }

   bool EquipManager::EquipSlot(size_t slotIndex, EquipHand hand,
      std::optional<std::chrono::steady_clock::time_point> pressedAt, bool* parked)
   {
      if (parked) {
         *parked = false;
      }
      // Get the slot content from cache (populated by update loop)
      // Returns by value — safe snapshot for cross-thread access.
      auto content = GetSlotContent(slotIndex);

      // Press grace (fPressGraceMs): a key whose item changed just before the
      // press, or while the tap waited out the double-tap window, acts on the
      // item the player was looking at. Everything below -- the Remembrance
      // note, the equip, the selection credit -- then concerns that item.
      if (pressedAt) {
         if (auto previous = ResolvePressGrace(slotIndex, content, *pressedAt)) {
            content = std::move(*previous);
         }
      }

      if (content.IsEmpty() || content.IsNoMatch()) {
      // NoMatch = slot shows "(No damage)" / "(Learning...)" — a normal state,
      // not an error; must bail before MarkHuginnEquip (formID is 0 here).
      logger::debug("[EquipManager] Slot {} has no equippable content"sv, slotIndex + 1);
      return false;
      }

      // Mark as Huginn-mediated equip BEFORE the game API call.
      // EquipSpell/EquipObject fire TESEquipEvent synchronously — ExternalEquipListener
      // checks IsRecentHuginnEquip(formID) within the suppression window, so the mark
      // must be set first. If the equip fails, the window expires harmlessly.
      // A hand equip parked at the gate below may go up to 3 s later, past
      // the window: the gate's act marks it again just before the engine
      // call (ActOnHandEquip).
      Learning::EquipSourceTracker::GetSingleton().MarkHuginnEquip(content.formID);

      // The page the key was pressed on: a parked equip keeps it, as the page
      // can change while the equip waits.
      const size_t pressPage = Slot::SlotAllocator::GetSingleton().GetCurrentPage();
      {
         auto& allocator = Slot::SlotAllocator::GetSingleton();
         const size_t page = pressPage;
         const auto age = Slot::SlotLocker::GetSingleton().GetKeyAge(slotIndex);
         Telemetry::SoakMetrics::GetSingleton().RecordSlotPress(
            page, slotIndex, allocator.IsRegularSlot(page, slotIndex),
            age ? age->ageSec : -1.0f, age ? std::string_view{ age->wasName } : std::string_view{});
      }

      // Remembrance: note the press, so what the equip takes off can be held
      // in this slot. Pressing the remembered item itself is the undo -- it
      // ends the hold, and it earns the learner nothing: Huginn did not
      // recommend it, the player put it back.
      bool pressedRemembered = false;
      bool remembers = false;   // a capture registered (not the undo): the gate re-times it if the equip waits
      {
         std::optional<Slot::Remembrance::Kind> kind;
         switch (content.type) {
         case UI::SlotContentType::Spell:
         case UI::SlotContentType::Wildcard:
         case UI::SlotContentType::MeleeWeapon:
         case UI::SlotContentType::RangedWeapon:
         case UI::SlotContentType::Torch:
            kind = Slot::Remembrance::Kind::Hand;
            break;
         case UI::SlotContentType::Ammo:
            kind = Slot::Remembrance::Kind::Ammo;
            break;
         default:
            break;  // used up, not worn: nothing is displaced
         }
         if (kind) {
            pressedRemembered = Slot::Remembrance::GetSingleton().OnSlotActivated(
               pressPage, slotIndex, content.formID, *kind);
            remembers = !pressedRemembered;
         }
      }

      // The armour skill gear took off, put back (0.24.64): an undo too.
      // Read before the equip, which ends the offer.
      const bool pressedPutBack = content.type == UI::SlotContentType::Apparel && g_apparelRegistry &&
         g_apparelRegistry->IsPutBackPress(content.formID, content.uniqueID);

      // A hand equip (0.24.26) goes through the hand equip gate: parked here,
      // equipped on the main thread once the hand(s) are not casting
      // (HandEquipGate.h). "Success" for it below means parked: the press's
      // bookkeeping after the switch (the own-press note, the combat upsert's
      // press gate, the selection or the swap-back withdrawal) is the PRESS's,
      // so it runs now, against the page and the moment of the press. The
      // gate holds the selection undecided while the equip waits, re-times it
      // and the own-press note when the equip goes, and withdraws a selection
      // this press opened if the equip never lands (dropped, replaced,
      // refused). Without the gate's hook, the old inline path.
      const bool viaGate = HandEquipGate::GetSingleton().UseGate();
      const auto pressMoment = pressedAt.value_or(std::chrono::steady_clock::now());
      std::optional<HandEquipRequest> toPark;   // parked after the bookkeeping below

      bool success = false;

      switch (content.type) {
      case UI::SlotContentType::Spell:
      case UI::SlotContentType::Wildcard:
      {
        // Look up spell by FormID (preferred) or fallback to name
        RE::SpellItem* spell = nullptr;

        if (content.formID != 0) {
           // Direct FormID lookup - fast and unambiguous
           auto* form = RE::TESForm::LookupByID(content.formID);
           if (form) {
            spell = form->As<RE::SpellItem>();
           }
           if (!spell) {
            logger::warn("[EquipManager] Spell FormID {:08X} not found or not a spell"sv, content.formID);
            return false;
           }
        } else {
           // Fallback to name lookup (legacy path)
           auto* dataHandler = RE::TESDataHandler::GetSingleton();
           if (!dataHandler) {
            logger::warn("[EquipManager] TESDataHandler not available"sv);
            return false;
           }

           for (auto* form : dataHandler->GetFormArray<RE::SpellItem>()) {
            if (form && form->GetName() == content.name) {
              spell = form;
              break;
            }
           }

           if (!spell) {
            logger::warn("[EquipManager] Spell '{}' not found by name"sv, content.name);
            return false;
           }
        }

        // Equip based on hand preference. Scrolls are items, not spells
        // (see EquipScrollToHand); ScrollItem derives from SpellItem, which
        // is how they reached EquipSpell in the first place.
        auto* scroll = spell->Is(RE::FormType::Scroll) ? static_cast<RE::ScrollItem*>(spell) : nullptr;
        if (viaGate) {
           toPark = MakeHandEquipRequest(slotIndex, pressPage, hand, content, spell->GetFormID(),
              spell->IsTwoHanded(), remembers, pressMoment);
           success = true;
           break;
        }
        auto equipTo = [&](bool leftHand) {
           return scroll ? EquipScrollToHand(scroll, leftHand) : EquipSpellToHand(spell, leftHand);
        };
        switch (hand) {
        case EquipHand::Right:
           success = equipTo(false);
           break;
        case EquipHand::Left:
           success = equipTo(true);
           break;
        case EquipHand::Both:
           // One scroll cannot be in two hands: equipping it as an item moves
           // the single copy to the left and empties the right. Both hands
           // only with two to spare; otherwise the right, as a tap would.
           if (scroll && Util::GetItemCountSafe(RE::PlayerCharacter::GetSingleton(), scroll) < 2) {
              success = equipTo(false);
           } else {
              success = equipTo(false) && equipTo(true);
           }
           break;
        }
      }
      break;

      case UI::SlotContentType::Potion:
      case UI::SlotContentType::Poison:
      case UI::SlotContentType::HealthPotion:
      case UI::SlotContentType::MagickaPotion:
      case UI::SlotContentType::StaminaPotion:
      success = UsePotion(content.formID);
      break;

      case UI::SlotContentType::MeleeWeapon:
      case UI::SlotContentType::RangedWeapon:
      {
        if (viaGate) {
           // Both hands' casters for a weapon held in both: a two-hander,
           // bow or crossbow (a staff is one-handed).
           const auto* weapon = RE::TESForm::LookupByID<RE::TESObjectWEAP>(content.formID);
           const bool both = weapon && (weapon->IsTwoHandedSword() || weapon->IsTwoHandedAxe() ||
                                        weapon->IsBow() || weapon->IsCrossbow());
           toPark = MakeHandEquipRequest(slotIndex, pressPage, hand, content, content.formID, both,
              remembers, pressMoment);
           success = true;
           break;
        }
        switch (hand) {
        case EquipHand::Right:
           success = EquipWeapon(content.formID, false, content.uniqueID);
           break;
        case EquipHand::Left:
           success = EquipWeapon(content.formID, true, content.uniqueID);
           break;
        case EquipHand::Both:
           // Both calls name the same stack. When the player owns only one
           // copy that is the duplication case EquipWeapon already guards by
           // taking it off the other hand first; naming the instance does not
           // change that, it just stops the second call picking a different
           // copy than the first.
           success = EquipWeapon(content.formID, false, content.uniqueID) &&
                     EquipWeapon(content.formID, true, content.uniqueID);
           break;
        }
      }
      break;

      case UI::SlotContentType::Ammo:
      success = EquipAmmo(content.formID);
      break;

      case UI::SlotContentType::SoulGem:
      success = UseSoulGem(content.formID);
      break;

      case UI::SlotContentType::Apparel:
      // A shield goes into the left hand (0.24.26): through the gate, as a
      // left-hand equip, like a torch. Other apparel stays inline.
      if (viaGate) {
         const auto* armor = RE::TESForm::LookupByID<RE::TESObjectARMO>(content.formID);
         if (armor && armor->IsShield()) {
            toPark = MakeHandEquipRequest(slotIndex, pressPage, EquipHand::Left, content, content.formID, false,
               remembers, pressMoment);
            success = true;
            break;
         }
      }
      success = EquipApparel(content.formID, content.uniqueID);
      break;

      case UI::SlotContentType::Torch:
      if (viaGate) {
         toPark = MakeHandEquipRequest(slotIndex, pressPage, hand, content, content.formID, false,
            remembers, pressMoment);
         success = true;
         break;
      }
      success = EquipTorch(content.formID);
      break;

      default:
      logger::warn("[EquipManager] Unknown slot content type"sv);
      break;
      }

      // The press grace's own-press exception reads this: a change that
      // follows the player's press on this key is the press's doing. (A
      // parked hand equip counts as acted on: the player pressed. It may land
      // up to 3 s later, past kOwnPressWindowMs, so the gate notes the key
      // again when it goes: ActOnHandEquip.)
      if (success) {
         NoteSlotAction(slotIndex, std::chrono::steady_clock::now());
         // And the combat upsert's press gate: the press acting is a press
         // too (it lands up to the double-tap window after the key went down).
         Slot::SlotLocker::GetSingleton().NoteKeyPress(slotIndex);
      }

      // A remembered item put back is the player's undo, not a selection --
      // and if its equip event already recorded one, that is withdrawn.
      if (success && (pressedRemembered || pressedPutBack)) {
         Learning::SelectionTracker::GetSingleton().Withdraw(content.formID,
            pressedPutBack ? Apparel::kPutBackUndo : "Remembrance swap-back"sv);
      } else if (success && m_equipCallback) {
         const bool opened = m_equipCallback(content.formID, slotIndex);
         // Only a record this press opened is the gate's to withdraw: a press
         // of an item already pending (a second press, an outside pick) opened
         // none, and must not take another press's selection with it.
         if (toPark) {
            toPark->selected = opened;
         }
      }

      // Last, so the selection exists before the gate can act on (or
      // withdraw) the equip from the main thread.
      if (toPark) {
         HandEquipGate::GetSingleton().Park(std::move(*toPark));
         if (parked) {
            *parked = true;
         }
      }

      return success;
   }

   HandEquipRequest EquipManager::MakeHandEquipRequest(size_t slotIndex, size_t page, EquipHand hand,
      const UI::SlotContent& content, RE::FormID formID, bool occupiesBoth, bool remembers,
      std::chrono::steady_clock::time_point pressedAt)
   {
      HandEquipRequest r;
      r.slotIndex = slotIndex;
      r.page = page;
      r.hand = hand;
      r.type = content.type;
      r.formID = formID;
      r.uniqueID = content.uniqueID;
      r.name = content.name;
      r.occupiesBoth = occupiesBoth;
      r.remembers = remembers;
      r.pressedAt = pressedAt;
      r.parkedAt = std::chrono::steady_clock::now();
      return r;
   }

   HandEquipResult EquipManager::ActOnHandEquip(const HandEquipRequest& r)
   {
      HandEquipResult result;
      auto* player = RE::PlayerCharacter::GetSingleton();
      if (!player) {
         return result;
      }

      // Marked again, just before the engine call: the press's mark
      // (EquipSlot) is up to 3 s old, past the 400 ms window the
      // TESEquipEvent sinks read it in.
      Learning::EquipSourceTracker::GetSingleton().MarkHuginnEquip(r.formID);

      // Both hands as the engine has them just before a Huginn hand equip:
      // what to read a stuck graph after it against (2026-10-31 00:38).
      // Formatted only when it will be written (graph variable reads).
      if (spdlog::default_logger()->should_log(spdlog::level::debug)) {
         logger::debug("[HandEquip] equipping key {} '{}' ({:08X}) -> {} hand, {:.0f} ms after the key went down | {}"sv,
            r.slotIndex + 1, r.name, r.formID,
            r.hand == EquipHand::Left ? "left" : r.hand == EquipHand::Both ? "both" : "right",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r.pressedAt).count(),
            State::HandModelProbe::DescribeForEquip(player));
      }

      switch (r.type) {
      case UI::SlotContentType::Spell:
      case UI::SlotContentType::Wildcard:
      {
         auto* spell = RE::TESForm::LookupByID<RE::SpellItem>(r.formID);
         if (!spell) {
            logger::warn("[EquipManager] Spell FormID {:08X} not found or not a spell"sv, r.formID);
            return result;
         }
         // The same hand rules as EquipSlot's inline path; the last equip of
         // the press redraws.
         auto* scroll = spell->Is(RE::FormType::Scroll) ? static_cast<RE::ScrollItem*>(spell) : nullptr;
         auto equipTo = [&](bool leftHand, bool last) {
            return scroll ? EquipScrollToHand(scroll, leftHand, last) : EquipSpellToHand(spell, leftHand, last);
         };
         switch (r.hand) {
         case EquipHand::Right:
            result.success = equipTo(false, true);
            break;
         case EquipHand::Left:
            result.success = equipTo(true, true);
            break;
         case EquipHand::Both:
            if (scroll && Util::GetItemCountSafe(player, scroll) < 2) {
               result.success = equipTo(false, true);
            } else {
               result.success = equipTo(false, false) && equipTo(true, true);
            }
            break;
         }
         break;
      }

      case UI::SlotContentType::MeleeWeapon:
      case UI::SlotContentType::RangedWeapon:
      {
         bool retryRight = false;
         bool retryLeft = false;
         const uint8_t attempt = r.handSwapAttempt;
         switch (r.hand) {
         case EquipHand::Right:
            result.success = EquipWeapon(r.formID, false, r.uniqueID, attempt, true, &retryRight);
            break;
         case EquipHand::Left:
            result.success = EquipWeapon(r.formID, true, r.uniqueID, attempt, true, &retryLeft);
            break;
         case EquipHand::Both:
            result.success = EquipWeapon(r.formID, false, r.uniqueID, attempt, false, &retryRight) &&
                             EquipWeapon(r.formID, true, r.uniqueID, attempt, true, &retryLeft);
            break;
         }
         if (retryRight && retryLeft) {
            result.retry = EquipHand::Both;
         } else if (retryRight) {
            result.retry = EquipHand::Right;
         } else if (retryLeft) {
            result.retry = EquipHand::Left;
         }
         break;
      }

      case UI::SlotContentType::Torch:
         result.success = EquipTorch(r.formID);
         break;

      case UI::SlotContentType::Apparel:   // a shield
         result.success = EquipApparel(r.formID, r.uniqueID);
         break;

      default:
         logger::warn("[EquipManager] Not a hand equip at the gate (type {})"sv, static_cast<int>(r.type));
         break;
      }

      // The press's own-press note again, now that the equip lands: the
      // press grace's own-press window (kOwnPressWindowMs, 2 s) and the
      // combat upsert's press gate run from here, as they did from the
      // equip before the gate. Only on the page the key was pressed on: the
      // note is per key of the page shown.
      if (result.success && !result.retry && Slot::SlotAllocator::GetSingleton().GetCurrentPage() == r.page) {
         NoteSlotAction(r.slotIndex, std::chrono::steady_clock::now());
         Slot::SlotLocker::GetSingleton().NoteKeyPress(r.slotIndex);
      }
      return result;
   }
}
