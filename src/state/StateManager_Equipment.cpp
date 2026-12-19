// =============================================================================
// StateManager_Equipment.cpp - Player equipment polling
// =============================================================================
// Part of StateManager implementation split (v0.6.x Phase 6)
// Polls: weapons, ammo, charge tracking, shield
// Updates: PlayerActorState equipment fields
// =============================================================================

#include "../PCH.h"
#include "StateManager.h"
#include "StateConstants.h"
#include "../Profiling.h"
#include "../core/WeaponLoadout.h"
#include "../core/WeaponCoat.h"       // pure: the poison on the weapon a poison goes on (0.24.71)
#include "../util/InventoryUtil.h"
#include "DropAheadProbe.h"   // GameSeconds: the hand charge's settle clock

namespace Huginn::State
{
   namespace
   {
      double SteadyNowMs() noexcept
      {
         return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
      }
   }

   void StateManager::NotePoisonPicked(RE::FormID formID) noexcept
   {
      std::lock_guard lock(m_poisonPickedMutex);
      m_poisonPicked = formID;
      m_poisonPickedMs = SteadyNowMs();
   }

   bool StateManager::PollPlayerEquipment()
   {
      Huginn_ZONE_NAMED("PollPlayerEquipment");
      // Pattern from EquipmentSensor.cpp
      // Due to complexity, this is a simplified implementation
      // Full implementation would include inventory traversal for charge/ammo

      auto* player = RE::PlayerCharacter::GetSingleton();
      if (!player) {
      std::unique_lock lock(m_playerMutex);
      // Clear equipment state
      m_playerState.hasEnchantedWeapon = false;
      m_playerState.hasBowEquipped = false;
      m_playerState.hasCrossbowEquipped = false;
      m_playerState.hasMeleeEquipped = false;
      m_playerState.hasStaffEquipped = false;
      m_playerState.hasShieldEquipped = false;
      m_playerState.hasOneHandedEquipped = false;
      m_playerState.hasTwoHandedEquipped = false;
      m_playerState.hasQuarterstaffEquipped = false;
      m_playerState.hasSpellEquipped = false;
      m_playerState.hasTorchEquipped = false;
      m_playerState.equippedTorchFormID = 0;
      m_playerState.weaponCoat = 0;
      m_weaponCoatApplying = false;
      return false;
      }

      // Get equipped weapons
      auto* rightHand = player->GetEquippedObject(false);
      auto* leftHand = player->GetEquippedObject(true);

      // Build new equipment state
      bool newHasEnchantedWeapon = false;
      bool newHasBowEquipped = false;
      bool newHasCrossbowEquipped = false;
      bool newHasMeleeEquipped = false;
      bool newHasStaffEquipped = false;
      bool newHasShieldEquipped = false;
      bool newHasOneHandedEquipped = false;
      bool newHasTwoHandedEquipped = false;
      bool newHasQuarterstaffEquipped = false;   // 0.23.51: the need vector only (core/WeaponLoadout.h)
      bool newHasSpellEquipped = false;
      bool newHasTorchEquipped = false;
      RE::FormID newEquippedTorch = 0;
      RE::FormID newRightHandWeapon = 0;
      RE::FormID newLeftHandWeapon = 0;
      RE::FormID newRightHandSpell = 0;
      RE::FormID newLeftHandSpell = 0;
      RE::FormID newEquippedShield = 0;
      float rightPlayerEnchantCapacity = 0.0f;  // set when the right hand's enchantment is the player's

      // Check right hand
      if (rightHand) {
      if (auto* weapon = rightHand->As<RE::TESObjectWEAP>()) {
        newRightHandWeapon = rightHand->GetFormID();

        auto weaponType = weapon->GetWeaponType();

        // Debug: Log weapon details for troubleshooting mod compatibility
        auto* enchForm = weapon->As<RE::TESEnchantableForm>();
        logger::trace("[Equipment] Right hand: {} (type={}, formEnch={}, amountEnch={})"sv,
           weapon->GetName(),
           static_cast<int>(weaponType),
           enchForm && enchForm->formEnchanting ? "yes" : "no",
           enchForm ? enchForm->amountofEnchantment : 0);

        switch (weaponType) {
           case RE::WEAPON_TYPE::kOneHandSword:
           case RE::WEAPON_TYPE::kOneHandDagger:
           case RE::WEAPON_TYPE::kOneHandAxe:
           case RE::WEAPON_TYPE::kOneHandMace:
            newHasOneHandedEquipped = true;
            newHasMeleeEquipped = true;
            break;
           case RE::WEAPON_TYPE::kTwoHandSword:
           case RE::WEAPON_TYPE::kTwoHandAxe:
            newHasTwoHandedEquipped = true;
            newHasMeleeEquipped = true;
            newHasQuarterstaffEquipped = Core::Loadout::IsQuarterstaff(true,
               [weapon](std::string_view kw) { return weapon->HasKeywordString(kw); });
            break;
           case RE::WEAPON_TYPE::kBow:
            newHasBowEquipped = true;
            break;
           case RE::WEAPON_TYPE::kCrossbow:
            newHasCrossbowEquipped = true;
            break;
           case RE::WEAPON_TYPE::kStaff:
            newHasStaffEquipped = true;
            break;
           default:
            break;
        }

        // Check for enchantment
        auto* enchantable = weapon->As<RE::TESEnchantableForm>();
        if (enchantable && enchantable->formEnchanting) {
           newHasEnchantedWeapon = true;
        } else if (const float capacity = Util::WornEnchantmentCapacity(player, false); capacity > 0.0f) {
           // A player enchantment: nothing on the form, the enchantment and
           // its capacity on the worn stack.
           newHasEnchantedWeapon = true;
           rightPlayerEnchantCapacity = capacity;
        }
        // v0.10.0: Staves are inherently enchanted (use charges when casting)
        // They don't use formEnchanting but are still "enchanted weapons"
        if (weaponType == RE::WEAPON_TYPE::kStaff) {
           newHasEnchantedWeapon = true;
        }
      } else if (rightHand->As<RE::SpellItem>()) {  // Type check only, spell details not needed
        newRightHandSpell = rightHand->GetFormID();
        newHasSpellEquipped = true;
      }
      }

      // Check left hand
      if (leftHand) {
      if (auto* weapon = leftHand->As<RE::TESObjectWEAP>()) {
        newLeftHandWeapon = leftHand->GetFormID();

        auto weaponType = weapon->GetWeaponType();
        switch (weaponType) {
           case RE::WEAPON_TYPE::kOneHandSword:
           case RE::WEAPON_TYPE::kOneHandDagger:
           case RE::WEAPON_TYPE::kOneHandAxe:
           case RE::WEAPON_TYPE::kOneHandMace:
            newHasOneHandedEquipped = true;
            newHasMeleeEquipped = true;
            break;
           default:
            break;
        }
      } else if (auto* armor = leftHand->As<RE::TESObjectARMO>()) {
        if (armor->IsShield()) {
           newHasShieldEquipped = true;
           newEquippedShield = leftHand->GetFormID();
        }
      } else if (leftHand->As<RE::TESObjectLIGH>()) {
        newHasTorchEquipped = true;
        newEquippedTorch = leftHand->GetFormID();
      } else if (leftHand->As<RE::SpellItem>()) {  // Type check only, spell details not needed
        newLeftHandSpell = leftHand->GetFormID();
        newHasSpellEquipped = true;
      }
      }

      // 0.24.71: the poison on the weapon a new poison would go on
      // (core/WeaponCoat.h): the right hand's weapon, else the left's. The coat
      // is read from the hand's worn stack (Util::WornPoison), only for a
      // weapon that takes poison; the left one only when the right takes none.
      RE::FormID newWeaponCoat = 0;
      bool coatApplying = false;   // 0.24.73: the coat is a poison just picked, not on the weapon yet
      {
      const auto handOf = [player](RE::TESForm* obj, bool left, bool readCoat) {
        Core::WeaponCoat::Hand h;
        auto* w = obj ? obj->As<RE::TESObjectWEAP>() : nullptr;
        if (!w) return h;
        h.weapon = w->GetFormID();
        h.staff = w->GetWeaponType() == RE::WEAPON_TYPE::kStaff;
        if (readCoat && !h.staff) {
           const auto coat = Util::WornPoison(player, left);
           h.poison = coat.poison;
           h.charges = coat.charges;
        }
        return h;
      };
      const auto coatRight = handOf(rightHand, false, true);
      const auto coatLeft = handOf(leftHand, true, !Core::WeaponCoat::TakesPoison(coatRight));
      newWeaponCoat = Core::WeaponCoat::TargetCoat(coatRight, coatLeft);
      // 0.24.73: a poison picked and not on the weapon yet counts as its coat
      // (core/WeaponCoat.h EffectiveCoat); forgotten once the weapon shows a
      // coat or the hold runs out.
      {
         std::lock_guard pickLock(m_poisonPickedMutex);
         const Core::WeaponCoat::Applying picked{ m_poisonPicked, m_poisonPickedMs };
         const double nowMs = SteadyNowMs();
         const auto effective = Core::WeaponCoat::EffectiveCoat(newWeaponCoat, coatRight, coatLeft, picked, nowMs);
         coatApplying = newWeaponCoat == 0 && effective != 0;
         if (newWeaponCoat != 0 || !Core::WeaponCoat::ApplyingLive(picked, nowMs)) m_poisonPicked = 0;
         newWeaponCoat = effective;
      }
      }

      // Weapon charge via Actor Values (v0.12.x: replaces unreliable ExtraCharge traversal)
      // Skyrim tracks weapon charge as kRightItemCharge / kLeftItemCharge actor values,
      // which is what the game's own HUD reads. ExtraCharge is created only on a
      // weapon's first use (none = full); once it exists it was seen current, in
      // hand and after (2026-12-01, core/HandCharge.h).
      float newWeaponChargePercent = DefaultState::FULL_CHARGE;
      RE::FormID chargedRightWeapon = 0;
      float maxCharge = 0.0f;
      float currentCharge = 0.0f;
      if (newHasEnchantedWeapon && rightHand) {
      auto* weapon = rightHand->As<RE::TESObjectWEAP>();
      auto* enchantable = weapon ? weapon->As<RE::TESEnchantableForm>() : nullptr;
      if (enchantable) {
        // The form's capacity, or the player enchantment's when the form has
        // none. The current charge is kRightItemCharge either way -- the AV
        // the game's HUD reads tracks both kinds.
        maxCharge = enchantable->amountofEnchantment > 0
           ? static_cast<float>(enchantable->amountofEnchantment)
           : rightPlayerEnchantCapacity;
        if (maxCharge > 0.0f) {
           chargedRightWeapon = newRightHandWeapon;
           currentCharge = player->AsActorValueOwner()->GetActorValue(
            RE::ActorValue::kRightItemCharge);
        }
      }
      }
      // 0.24.47: the AV lags an equip -- a full staff equipped into an empty
      // hand read 0 at the next poll (2026-12-01 08:14:21) and put a soul gem
      // on a key with "Low Charge". Until it reads above 0 (or 3 s pass), the
      // worn stack's own charge stands in (core/HandCharge.h).
      {
        const bool doubting = m_rightChargeSettle.open || chargedRightWeapon != m_rightChargeSettle.form;
        const std::optional<float> stackCharge = (chargedRightWeapon != 0 && doubting && !(currentCharge > 0.0f))
           ? Util::WornStackCharge(player, false)
           : std::nullopt;
        const Core::Charge::HandSettle before = m_rightChargeSettle;
        // The game clock (0.24.48): it stands still while the game is paused,
        // as the AV does, so an equip in the inventory menu is still doubted
        // after it (the steady clock ran the 3 s out inside the menu).
        const double now = DropAheadProbe::GameSeconds();
        if (chargedRightWeapon != 0) {
           newWeaponChargePercent = Core::Charge::HandChargeFraction(m_rightChargeSettle, chargedRightWeapon,
            now, maxCharge, currentCharge, stackCharge);
        } else {
           (void)Core::Charge::HandChargeFraction(m_rightChargeSettle, 0, 0.0, 0.0f, 0.0f, std::nullopt);
        }
        // Transitions only: the doubt opening on a 0, and its end.
        const bool opened = m_rightChargeSettle.open && m_rightChargeSettle.form != before.form;
        if (opened) {
           logger::debug("[Equipment] Right hand charge: the actor value reads 0 after an equip; the stack's {} stands in until it reads above 0 (3 s at most)"sv,
            stackCharge ? fmt::format("{:.0f}/{:.0f}", *stackCharge, maxCharge) : std::string("(no ExtraCharge: full)"));
        }
        if (before.open && !m_rightChargeSettle.open && m_rightChargeSettle.form == before.form) {
           // Checks core/HandCharge.h's assumption: the stack's charge against the value that arrived.
           logger::debug("[Equipment] Right hand charge: the actor value {} after {:.0f} ms: {:.0f}/{:.0f}; the stack held {}"sv,
            currentCharge > 0.0f ? "arrived" : "still 0, believed", (now - before.since) * 1000.0,
            currentCharge, maxCharge,
            before.stackUsed >= 0.0f ? fmt::format("{:.0f}", before.stackUsed) : std::string("no ExtraCharge"));
        }
      }

      // Ammo count via inventory traversal
      const RE::TESBoundObject* equippedAmmo = nullptr;
      bool needAmmoCount = false;
      std::int32_t newArrowCount = DefaultState::NO_ARROWS;
      std::int32_t newBoltCount = DefaultState::NO_ARROWS;

      // Get equipped ammo for bows/crossbows
      RE::FormID newAmmoFormID = 0;
      float newAmmoDamage = 0.0f;
      // Read whether or not a bow is in hand: ammo stays equipped when the bow
      // goes away, and a bow on a key -- recommended, or held by Remembrance
      // -- has no other way to show how many arrows it would fire. Nothing
      // gates on the count without also checking the bow (IsOutOfArrows,
      // LowAmmo), so a count beside no bow changes no rule.
      {
      equippedAmmo = player->GetCurrentAmmo();
      needAmmoCount = (equippedAmmo != nullptr);
      if (equippedAmmo) {
        newAmmoFormID = equippedAmmo->GetFormID();
        if (auto* ammo = equippedAmmo->As<RE::TESAmmo>()) {
           newAmmoDamage = ammo->GetRuntimeData().data.damage;
        }
      }
      }

      // How many of the equipped ammo the player actually has. Base container
      // plus changes delta, not the delta on its own -- the loop that used to sit
      // here read `entry->countDelta` into these two fields directly, and for the
      // arrows a character STARTS with that is how many they have spent. Three
      // consumers read them and all three were wrong for starting ammo:
      // IntuitionMenu gates on `count > 0` and so silently dropped the count
      // beside the bow, OverrideManager clamped the negative to 0 and could
      // announce an empty quiver to a player holding thirteen arrows, and
      // PlayerActorState::IsOutOfArrows -- which is `== 0` -- made
      // the old context rules weight ammo up for a full one that had no changes entry
      // at all. Same bug the WeaponRegistry fast path had, fixed in #131; that
      // fix could not cover these, because it lives on InventoryAmmo::baseCount
      // and StateManager has no registry.
      if (needAmmoCount) {
      const std::int32_t count = Util::GetItemCountSafe(player, equippedAmmo);
      // The ammo decides which count it is, not the weapon in hand.
      const auto* ammo = equippedAmmo->As<RE::TESAmmo>();
      // (TESAmmo::IsBolt is non-const; it reads this flag.)
      if (ammo && ammo->GetRuntimeData().data.flags.none(RE::AMMO_DATA::Flag::kNonBolt)) {
        newBoltCount = count;
      } else {
        newArrowCount = count;
      }
      }

      // Update equipment state with change detection
      // One pair per field, not one shared pair. Both CAN change on the same
      // tick -- swapping a crossbow for a bow moves boltCount to 0 and
      // arrowCount off it -- and a single `prev` let the second branch overwrite
      // the first, printing one line with the other field's "from" value.
      bool arrowCountChanged = false;
      bool boltCountChanged = false;
      std::int32_t prevArrowCount = 0;
      std::int32_t prevBoltCount = 0;
      bool returnChanged = false;
      bool coatChanged = false;
      RE::FormID prevWeaponCoat = 0;
      bool prevCoatApplying = false;
      {
      std::unique_lock lock(m_playerMutex);
      bool changed = false;

      if (m_playerState.weaponCoat != newWeaponCoat || m_weaponCoatApplying != coatApplying) {
        prevWeaponCoat = m_playerState.weaponCoat;
        prevCoatApplying = m_weaponCoatApplying;
        // The same poison going on: not a change the filter sees, only the log's.
        coatChanged = m_playerState.weaponCoat != newWeaponCoat;
        changed = changed || coatChanged;
        m_playerState.weaponCoat = newWeaponCoat;
        m_weaponCoatApplying = coatApplying;
        if (!coatChanged) {
           logger::debug("[StateManager] Weapon coat {:08X} now on the weapon"sv, newWeaponCoat);
        }
      }

      if (m_playerState.hasEnchantedWeapon != newHasEnchantedWeapon) {
        m_playerState.hasEnchantedWeapon = newHasEnchantedWeapon;
        changed = true;
      }
      if (m_playerState.hasBowEquipped != newHasBowEquipped) {
        m_playerState.hasBowEquipped = newHasBowEquipped;
        changed = true;
      }
      if (m_playerState.hasCrossbowEquipped != newHasCrossbowEquipped) {
        m_playerState.hasCrossbowEquipped = newHasCrossbowEquipped;
        changed = true;
      }
      if (m_playerState.hasMeleeEquipped != newHasMeleeEquipped) {
        m_playerState.hasMeleeEquipped = newHasMeleeEquipped;
        changed = true;
      }
      if (m_playerState.hasStaffEquipped != newHasStaffEquipped) {
        m_playerState.hasStaffEquipped = newHasStaffEquipped;
        changed = true;
      }
      if (m_playerState.hasShieldEquipped != newHasShieldEquipped) {
        m_playerState.hasShieldEquipped = newHasShieldEquipped;
        changed = true;
      }
      if (m_playerState.hasOneHandedEquipped != newHasOneHandedEquipped) {
        m_playerState.hasOneHandedEquipped = newHasOneHandedEquipped;
        changed = true;
      }
      if (m_playerState.hasTwoHandedEquipped != newHasTwoHandedEquipped) {
        m_playerState.hasTwoHandedEquipped = newHasTwoHandedEquipped;
        changed = true;
      }
      if (m_playerState.hasQuarterstaffEquipped != newHasQuarterstaffEquipped) {
        m_playerState.hasQuarterstaffEquipped = newHasQuarterstaffEquipped;
        changed = true;
      }
      if (m_playerState.hasSpellEquipped != newHasSpellEquipped) {
        m_playerState.hasSpellEquipped = newHasSpellEquipped;
        changed = true;
      }
      if (m_playerState.hasTorchEquipped != newHasTorchEquipped) {
        m_playerState.hasTorchEquipped = newHasTorchEquipped;
        changed = true;
      }
      if (m_playerState.equippedTorchFormID != newEquippedTorch) {
        m_playerState.equippedTorchFormID = newEquippedTorch;
        changed = true;
      }
      if (m_playerState.rightHandWeapon != newRightHandWeapon) {
        m_playerState.rightHandWeapon = newRightHandWeapon;
        changed = true;
      }
      if (m_playerState.leftHandWeapon != newLeftHandWeapon) {
        m_playerState.leftHandWeapon = newLeftHandWeapon;
        changed = true;
      }
      if (m_playerState.rightHandSpell != newRightHandSpell) {
        m_playerState.rightHandSpell = newRightHandSpell;
        changed = true;
      }
      if (m_playerState.leftHandSpell != newLeftHandSpell) {
        m_playerState.leftHandSpell = newLeftHandSpell;
        changed = true;
      }
      if (m_playerState.equippedShield != newEquippedShield) {
        m_playerState.equippedShield = newEquippedShield;
        changed = true;
      }
      // Weapon charge and ammo tracking (Phase 5 fix)
      if (std::abs(m_playerState.weaponChargePercent - newWeaponChargePercent) >= Epsilon::WEAPON_CHARGE) {
        m_playerState.weaponChargePercent = newWeaponChargePercent;
        changed = true;
      }
      if (m_playerState.arrowCount != newArrowCount) {
        prevArrowCount = m_playerState.arrowCount;
        arrowCountChanged = true;
        m_playerState.arrowCount = newArrowCount;
        changed = true;
      }
      if (m_playerState.boltCount != newBoltCount) {
        prevBoltCount = m_playerState.boltCount;
        boltCountChanged = true;
        m_playerState.boltCount = newBoltCount;
        changed = true;
      }
      if (m_playerState.equippedAmmoFormID != newAmmoFormID) {
        m_playerState.equippedAmmoFormID = newAmmoFormID;
        changed = true;
      }
      if (std::abs(m_playerState.equippedAmmoDamage - newAmmoDamage) >= 0.1f) {
        m_playerState.equippedAmmoDamage = newAmmoDamage;
        changed = true;
      }

      if (changed) {
#ifdef _DEBUG
        logger::trace("[StateManager] PlayerEquipment changed"sv);
#endif
      }
      returnChanged = changed;
      }

      // Transition only, and outside the lock. This is the number the widget
      // prints beside the bow and the one LowAmmo fires on, and until v0.21.11
      // it was a delta -- there was no way to see that from the log, because the
      // only line here said "PlayerEquipment changed". One line per shot while
      // shooting, silent otherwise.
      if (arrowCountChanged || boltCountChanged) {
      // The pipeline's hash gate cannot see these fields, so say so explicitly
      // or the widget keeps last run's number. See ConsumeAmmoCountChanged.
      m_ammoCountChanged.store(true, std::memory_order_release);

      // The label follows the FIELD that changed, not the equipped weapon. It
      // used to read `newHasBowEquipped`, which mislabels every line where the
      // two disagree -- unequipping a bow holding 18 arrows drives arrowCount
      // to 0 with no bow equipped, and printed "bolts 18 -> 0".
      if (arrowCountChanged) {
        logger::debug("[StateManager] arrows {} -> {}"sv, prevArrowCount, newArrowCount);
      }
      if (boltCountChanged) {
        logger::debug("[StateManager] bolts {} -> {}"sv, prevBoltCount, newBoltCount);
      }
      }

      // 0.24.71: the weapon's poison coat, transitions only (a poison put on,
      // its charges run out, a weapon with another coat drawn).
      if (coatChanged) {
      m_weaponCoatChanged.store(true, std::memory_order_release);
      const auto nameOf = [](RE::FormID id, bool applying) -> std::string {
        if (!id) return "none";
        const auto* form = RE::TESForm::LookupByID(id);
        return std::format("{:08X} '{}'{}", id, form ? form->GetName() : "?", applying ? " (picked, going on)" : "");
      };
      logger::info("[StateManager] Weapon coat: {} -> {} (other poisons {})"sv, nameOf(prevWeaponCoat, prevCoatApplying),
         nameOf(newWeaponCoat, coatApplying), newWeaponCoat ? "filtered: weapon_poisoned" : "offered");
      }

      return returnChanged;  // Stage 3b: Return change detection flag
   }

} // namespace Huginn::State
