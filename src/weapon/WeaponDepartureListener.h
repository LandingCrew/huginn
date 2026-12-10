#pragma once

#include "Globals.h"
#include "core/InventoryArrival.h"
#include "display/WheelUidFilter.h"
#include "learning/SelectionLogV3.h"
#include "learning/item/ItemRegistry.h"
#include "scroll/ScrollRegistry.h"
#include "weapon/WeaponRegistry.h"

namespace Huginn::Weapon
{
    // =========================================================================
    // WEAPON DEPARTURE LISTENER - a weapon leaving the player reconciles now;
    // anything a registry tracks reaching the player is registered now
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
    // ARRIVALS (0.24.62). Every registry learned about a form the player did
    // not carry before only on its 30 s reconcile: the 500 ms delta scans
    // (items, scrolls, RefreshCharges' ammo pass) follow tracked forms' counts
    // and never add one. So a weapon, potion, poison, food, soul gem or scroll
    // picked up, looted, bought, taken or crafted could not be recommended for
    // up to 30 s, and its first pick from the inventory menu was logged as a
    // reach-in for something Huginn could not have known ('Nordic Sword'
    // 0401CDB1, 2026-12-07: equipped 19:49:53 `case=A filtered_by=not-
    // gathered`, added by the reconcile at 19:50:10). This sink now routes an
    // arrival (core/InventoryArrival.h, ClassifyContainerChange):
    //   - a weapon, or ammo of a type the registry does not track: the weapon
    //     reconcile on the next tick (RequestArrivalReconcile), at most once per
    //     500 ms. A tracked ammo type asks nothing (RefreshCharges follows its
    //     count at 2 Hz): one reconcile per NEW type, never one per arrow; nor
    //     does any type while the registry is full (MAX_TRACKED_AMMO);
    //   - an alchemy item or soul gem, or a scroll: the next delta scan of that
    //     registry also registers what it finds untracked (RequestArrivalScan);
    //     the scan runs every 500 ms anyway, so this adds no inventory walk.
    // Arrivals and departures alike only while the inventory's extra data
    // may be read (SelectionLogV3::IsInventoryExtraReadable): a load rebuilds
    // or reconciles the item and scroll registries, and its weapon pass and
    // the primed reconcile read the weapons -- what came or went in the
    // window included. A weapon request in the window would run a degraded
    // reconcile whose timer stamp cancels the primed retry (a script
    // stripping a weapon on load did this before 0.24.62). Every flag is also
    // cleared at kPreLoadGame. One flag per
    // registry: a Take All or a merchant's basket, whose events fire in one
    // main-thread call, is one pass. The pass marks the page dirty when it adds
    // a form, and the same tick's pipeline gathers it -- ticks and pipeline
    // runs go on while a pausing menu is open, so the inventory menu sees a new
    // weapon a tick after it arrives (an item within 500 ms). Tempering changes
    // a stack's extra data in place and is not expected to fire this event;
    // the 30 s reconcile still reads it.
    //
    // Departures stay weapons only. Ammo leaving is counted at 2 Hz by
    // RefreshCharges, which already reports a type that runs out (firing
    // arrows would otherwise request a full reconcile per shot); items and
    // scrolls see a tracked form leave through their delta scan.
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
            if (!event || event->baseObj == 0 || event->itemCount <= 0) {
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
            using Core::InventoryArrival::Kind;
            using Core::InventoryArrival::Ask;
            auto* form = RE::TESForm::LookupByID(event->baseObj);
            Kind kind = Kind::Other;
            if (form) {
                switch (form->GetFormType()) {
                case RE::FormType::Weapon:      kind = Kind::Weapon; break;
                case RE::FormType::Ammo:        kind = Kind::Ammo; break;
                case RE::FormType::AlchemyItem:
                case RE::FormType::SoulGem:     kind = Kind::Item; break;
                case RE::FormType::Scroll:      kind = Kind::Scroll; break;
                default: break;
                }
            }
            if (kind == Kind::Other) {
                return RE::BSEventNotifyControl::kContinue;
            }
            // Arrivals and departures alike (0.24.62): a load's own passes and
            // the primed reconcile read what came or went in the window.
            const bool extraReadable = Learning::SelectionLogV3::IsInventoryExtraReadable();
            // The registry's lock, only for an ammo arrival that may ask.
            Weapon::WeaponRegistry::AmmoRoom ammo;
            if (kind == Kind::Ammo && toPlayer && !fromPlayer && extraReadable && g_weaponRegistry) {
                ammo = g_weaponRegistry->AmmoRoomFor(event->baseObj);
            }
            // One request per pass however many go or come (a merchant sale,
            // a Take All). The pass decides whether a TRACKED stack left or a
            // new one arrived; a form it already knows costs nothing new.
            switch (Core::InventoryArrival::ClassifyContainerChange(
                        { kind, event->itemCount, fromPlayer, toPlayer, extraReadable, ammo.tracked,
                          ammo.full })) {
            case Ask::WeaponDeparture:
                if (g_weaponRegistry) g_weaponRegistry->RequestReconcile();
                break;
            case Ask::WeaponArrival:
                if (g_weaponRegistry) {
                    g_weaponRegistry->RequestArrivalReconcile();
                    logger::debug("[WeaponRegistry] {:08X} x{} arrived (from {:08X}): reconcile requested"sv,
                        event->baseObj, event->itemCount, event->oldContainer);
                }
                break;
            case Ask::ItemArrival:
                if (g_itemRegistry) g_itemRegistry->RequestArrivalScan();
                break;
            case Ask::ScrollArrival:
                if (g_scrollRegistry) g_scrollRegistry->RequestArrivalScan();
                break;
            case Ask::None:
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
