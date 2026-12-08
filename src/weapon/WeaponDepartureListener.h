#pragma once

#include "Globals.h"
#include "core/WeaponArrival.h"
#include "display/WheelUidFilter.h"
#include "learning/SelectionLogV3.h"
#include "weapon/WeaponRegistry.h"

namespace Huginn::Weapon
{
    // =========================================================================
    // WEAPON DEPARTURE LISTENER - a weapon leaving or reaching the player
    // reconciles now
    // =========================================================================
    // The weapon registry removes a weapon that left the inventory only on its
    // 30 s reconcile, so a dropped, disarmed, sold or stored weapon stayed on
    // its key until then, and a press on it was refused: the Staff of
    // Wandering Stars, gone at some point before 20:58:15 and refused by
    // EquipManager then; the same staff seated again at 21:00:05 and removed
    // by the reconcile at 21:00:15 (2026-10-10, trace-05). The item and scroll
    // registries see a departure within 500 ms through their delta scan;
    // weapons have no such scan (it would mean per-stack metadata twice a
    // second), so this asks for the reconcile instead, as ApparelWornListener
    // does for armour. TESContainerChangedEvent fires after the removal, so
    // the reconcile on the next tick no longer finds the weapon.
    //
    // ARRIVALS (0.24.62). A weapon that REACHES the player -- picked up,
    // looted, bought, taken from a container, crafted at a forge -- was unknown
    // to the registry until the same 30 s reconcile, so nothing could
    // recommend it and its first pick from the inventory menu was logged as a
    // reach-in for something Huginn could not have known ('Nordic Sword'
    // 0401CDB1, 2026-12-07: equipped 19:49:53 `case=A filtered_by=not-
    // gathered`, added by the reconcile at 19:50:10). Now it asks too
    // (RequestArrivalReconcile), only while the inventory's extra data may be
    // read (SelectionLogV3::IsInventoryExtraReadable; a load's own pass and
    // the primed reconcile read the inventory anyway), and the update loop
    // runs it on the next tick, at most once per 500 ms
    // (core/WeaponArrival.h). One flag: a Take All or a merchant's basket,
    // whose events fire in one main-thread call, is one reconcile. The
    // reconcile marks the page dirty when it adds the weapon, and the same
    // tick's pipeline gathers it -- ticks and pipeline runs go on while a
    // pausing menu is open, so the inventory menu sees it a tick after it
    // arrives. Tempering changes a stack's extra data in place and is not
    // expected to fire this event; the 30 s reconcile still reads it.
    //
    // Weapons only. Ammo is counted at 2 Hz by RefreshCharges, which already
    // reports a type that runs out, and firing arrows would otherwise request
    // a full reconcile per shot; picking arrows up would do the same. A type
    // the registry tracks shows its new count within 500 ms; a type it does
    // not (never carried, or removed after running out) still waits for the
    // 30 s reconcile.
    //
    // The FIRST EQUIP of a plain stack (0.23.40) asks for one too. A weapon
    // that was never equipped, tempered or enchanted has no ExtraUniqueID, so
    // the registry holds it as uniqueID 0, and while Wheeler drives a page it
    // stays off that page (display/WheelUidFilter.h). Equipping it gives it
    // one, but the registry would only read it at the 30 s reconcile -- and
    // meanwhile the Swap Back hold for it, and any lock on it, has nothing to
    // show. Asked only where it matters -- a page hides uid-less gear, so
    // without Wheeler nothing changes -- when the registry holds a uniqueID-0
    // record of the form that the event's stack is not already known by, only
    // while the inventory's extra data may be read (no load under way, past
    // the post-load window: SelectionLogV3::IsInventoryExtraReadable), and
    // once per (form, stack) per load (core::ShouldRequestEquipReconcile).
    // The reconcile that follows treats the plain record giving way to the
    // new uniqueID as an upgrade, not a departure, so the key the player just
    // pressed keeps its lock (core/StackIdentity.h).
    // =========================================================================
    class WeaponDepartureListener final : public RE::BSTEventSink<RE::TESContainerChangedEvent>,
                                          public RE::BSTEventSink<RE::TESEquipEvent>
    {
    public:
        static WeaponDepartureListener& GetSingleton()
        {
            static WeaponDepartureListener instance;
            return instance;
        }

        RE::BSEventNotifyControl ProcessEvent(
            const RE::TESContainerChangedEvent* event,
            RE::BSTEventSource<RE::TESContainerChangedEvent>*) override
        {
            if (!event || !g_weaponRegistry || event->baseObj == 0 || event->itemCount <= 0) {
                return RE::BSEventNotifyControl::kContinue;
            }
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player) {
                return RE::BSEventNotifyControl::kContinue;
            }
            const RE::FormID playerID = player->GetFormID();
            const bool fromPlayer = event->oldContainer == playerID;
            const bool toPlayer = event->newContainer == playerID;
            if (!fromPlayer && !toPlayer) {
                return RE::BSEventNotifyControl::kContinue;
            }
            auto* form = RE::TESForm::LookupByID(event->baseObj);
            const bool isWeapon = form && form->GetFormType() == RE::FormType::Weapon;
            if (!isWeapon) {
                return RE::BSEventNotifyControl::kContinue;   // ammo included: RefreshCharges' 2 Hz count
            }
            // Read only for an arrival: a departure is not gated on it.
            const bool extraReadable = toPlayer && !fromPlayer && Learning::SelectionLogV3::IsInventoryExtraReadable();
            // One request per tick however many go or come (a merchant sale,
            // a Take All). The reconcile decides whether a TRACKED stack left
            // or a new one arrived; a weapon it already knows costs one
            // reconcile and changes nothing.
            switch (Core::WeaponArrival::ClassifyWeaponContainerChange({ isWeapon, event->itemCount, fromPlayer,
                        toPlayer, extraReadable })) {
            case Core::WeaponArrival::Ask::Departure:
                g_weaponRegistry->RequestReconcile();
                break;
            case Core::WeaponArrival::Ask::Arrival:
                g_weaponRegistry->RequestArrivalReconcile();
                logger::debug("[WeaponRegistry] {:08X} x{} arrived (from {:08X}): reconcile requested"sv,
                    event->baseObj, event->itemCount, event->oldContainer);
                break;
            case Core::WeaponArrival::Ask::None:
                break;
            }
            return RE::BSEventNotifyControl::kContinue;
        }

        RE::BSEventNotifyControl ProcessEvent(
            const RE::TESEquipEvent* event,
            RE::BSTEventSource<RE::TESEquipEvent>*) override
        {
            // Cheapest first: atomics, then the actor and form, and only then
            // Wheeler (AnyPageHidesUidlessGear takes WheelSync's page lock).
            if (!event || !event->equipped || !g_weaponRegistry ||
                !Learning::SelectionLogV3::IsInventoryExtraReadable() || !g_weaponRegistry->HasInstanceDetail()) {
                return RE::BSEventNotifyControl::kContinue;
            }
            if (event->actor.get() != RE::PlayerCharacter::GetSingleton()) {
                return RE::BSEventNotifyControl::kContinue;
            }
            auto* form = RE::TESForm::LookupByID(event->baseObject);
            if (!form || form->GetFormType() != RE::FormType::Weapon) {
                return RE::BSEventNotifyControl::kContinue;
            }
            if (!Display::AnyPageHidesUidlessGear()) {
                return RE::BSEventNotifyControl::kContinue;
            }
            if (g_weaponRegistry->RequestReconcileForEquip(event->baseObject, event->uniqueID,
                    /*pageHides=*/true, /*extraReadable=*/true)) {
                logger::debug("[WeaponRegistry] {:08X} equipped (uid{}) while held as uid 0: reconcile requested"sv,
                    event->baseObject, event->uniqueID);
            }
            return RE::BSEventNotifyControl::kContinue;
        }

    private:
        WeaponDepartureListener() = default;
        ~WeaponDepartureListener() override = default;
        WeaponDepartureListener(const WeaponDepartureListener&) = delete;
        WeaponDepartureListener& operator=(const WeaponDepartureListener&) = delete;
    };
}
