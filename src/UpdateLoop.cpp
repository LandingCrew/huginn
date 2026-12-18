#include "UpdateLoop.h"
#include "Globals.h"
#include "pipeline/PipelineCoordinator.h"
#include "effect/LiveValues.h"   // the held grading drains before the gate (0.24.30)
#include "Profiling.h"

#include "state/StateManager.h"
#include "candidate/CandidateGenerator.h"
#include "override/OverrideManager.h"
#include "slot/SlotAllocator.h"
#include "slot/SlotLocker.h"
#include "core/CombatLock.h"
#include "core/InventoryArrival.h"
#include "slot/Remembrance.h"
#include "wheeler/WheelerClient.h"
#include "learning/PipelineStateCache.h"
#include "learning/InventoryExitTracker.h"
#include "learning/SelectionTracker.h"
#include "learning/SelectionLogV3.h"
#include "learning/DiscoveryListener.h"
#include "learning/MenuPoisonTracker.h"
#include "util/ScopedTimer.h"
#include "util/InventoryUtil.h"
#include "weapon/WeaponRegistry.h"
#include "telemetry/SoakMetrics.h"
#include "needs/NeedMonitor.h"
#include "ui/IntuitionMenu.h"

// For the ProcessInventoryChanges constraint: std::same_as / std::convertible_to
// from <concepts>, std::remove_cvref_t from <type_traits>. Both explicit because
// nothing else under src/ pulls them in — they currently arrive through
// CommonLibSSE-NG's umbrella header (and MSVC's <concepts> happens to drag in
// <type_traits>), and this file would be the one that breaks, obscurely, if
// either stops being true.
#include <concepts>
#include <type_traits>

// std::count_if for the teardown guard — same reasoning as the two above.
#include <algorithm>

using namespace Huginn;

// =============================================================================
// CONSUMPTION HELPERS
// =============================================================================

// Does the player still carry at least one of this form, per the scan just
// taken? Tells SlotLocker a consumption (one fewer) from a departure (none
// left): a combat lock gives way only to the second.
static bool StillCarried(const Util::InventoryItemMap& inventory, RE::FormID formID)
{
    for (const auto& [object, data] : inventory) {
        if (object && object->GetFormID() == formID && data.first > 0) {
            return true;
        }
    }
    return false;
}

// Returns true if the count decrease was a real consumption (cast/drink/eat)
// rather than a drop/sell/store, which must not confirm anything — see
// InventoryExitTracker.
static bool IsConsumption(RE::FormID formID, int32_t delta)
{
    const int32_t removed = -delta;
    const int32_t transferred =
        Learning::InventoryExitTracker::GetSingleton().ClaimExits(formID, removed);
    return transferred < removed;
}

// A real consumption. Two separate things happen, and only one is learning:
//
// - Bookkeeping, always: the item starts its candidate cooldown, so it is not
//   re-offered the moment it is gone. (The slot lock was already broken by
//   the caller.) This used to be the CooldownSubscriber, which ran only when
//   a consumption was published -- now it follows the count drop itself.
//
// - Learning, only if a player selection is pending for it: the count drop
//   CONFIRMS that selection (SelectionTracker), which is then rewarded once,
//   on the state from when the player chose. A count drop with no selection
//   behind it -- a script drinking, a quest taking an item, a scroll cast
//   from a hand it was put in long ago -- teaches nothing. Before the one
//   selection path every drink earned a second, separate reward here.
//
// No post-load grace window any more. It existed because alt-start and
// settling scripts strip starter items in bulk right after a load, and every
// removal used to train the learner. Now a removal teaches only by confirming
// a selection the player made, and pending selections are cleared on load --
// so a strip has nothing to confirm, while a real key drink in the first
// seconds after a load must still be able to (code review of #163).
static void HandleConsumption(RE::FormID formID, std::string_view name, int32_t removed)
{
    auto& candidateGen = Candidate::CandidateGenerator::GetSingleton();
    if (candidateGen.IsInitialized()) {
        auto sourceType = Candidate::SourceType::Spell;
        if (auto* form = RE::TESForm::LookupByID(formID)) {
            if (form->Is(RE::FormType::AlchemyItem)) sourceType = Candidate::SourceType::Potion;
            else if (form->Is(RE::FormType::Scroll)) sourceType = Candidate::SourceType::Scroll;
        }
        candidateGen.StartCooldown(formID, sourceType);
    }

    if (!Learning::SelectionTracker::GetSingleton().OnConsumed(formID) &&
        !Learning::SelectionLogV3::OnConsumed(formID)) {   // R4: a pick the v3 log keeps on its own
        // 0.24.63: a poison applied from a menu fires no equip event, so no
        // selection is pending for it. Held until a weapon in hand is seen to
        // take it (MenuPoisonTracker::Resolve, after this scan).
        if (Learning::MenuPoisonTracker::OnUnclaimedDrop(formID, name, removed)) {
            return;
        }
        logger::debug("[Learning] Consumed with no selection behind it, teaches nothing: {} ({:08X})",
            name, formID);
        return;
    }
    // A pick confirmed (a Huginn key's poison): what Dual Wield Poisoning
    // adds to it is not a menu pick (MenuPoisonTracker).
    Learning::MenuPoisonTracker::OnConfirmedDrop(formID, removed);
}

// =============================================================================
// INVENTORY DELTA PROCESSING
// =============================================================================
// One consumption policy for every count-tracking registry: break the slot lock
// pinning the item, separate real consumption from drop/sell/store, and reward
// only the former.
//
// Templated rather than given a common base class: ItemChangeEvent and
// ScrollChangeEvent are independent structs that happen to agree on
// formID/name/delta, and both RefreshCounts overloads already take
// (player, InventoryItemMap). A shared base would exist solely to satisfy this
// one call.
//
// POLL THREAD ONLY. RefreshCounts populates unsynchronized scratch maps outside
// the registry mutex, which is safe only because it has a single caller on the
// poll thread (see ItemRegistry.h "Scratch maps for RefreshCounts delta scans").
// That invariant used to be self-evident from an inline call site; behind a
// helper built to be called from more places, it needs saying.
//
// `tag` is the log prefix ("ItemRegistry" / "ScrollRegistry"), kept verbatim so
// existing log greps still match. Returns true if any count changed — i.e. the
// widget needs a recompute, which is why the result must not be discarded:
// dropping it compiles cleanly and silently stops the widget refreshing on
// consumption.

template <typename Registry>
[[nodiscard]] static bool ProcessInventoryChanges(
    Registry& registry,
    std::string_view tag,
    RE::PlayerCharacter* player,
    const Util::InventoryItemMap& inventory,
    size_t liveCount,
    bool registerNew)
{
    // registerNew (0.24.62): an arrival is pending, so the scan also adds the
    // forms it finds untracked; each comes back as an acquisition (delta > 0),
    // which the loop below skips and the return value reports.
    auto changes = registry.RefreshCounts(player, inventory, registerNew);

    // Fail here, not somewhere inside the loop body, when a third registry turns
    // up whose change event doesn't carry these three fields.
    //
    // formID and delta demand the exact type: convertible_to would accept any
    // arithmetic type, so a registry declaring `float delta` for a charge delta
    // would pass and then narrow silently through IsConsumption() and
    // -change.delta. name stays convertible — std::string, const char* and
    // string_view are all fine to log.
    static_assert(
        requires(const typename decltype(changes)::value_type& c) {
            { c.name } -> std::convertible_to<std::string_view>;
            requires std::same_as<std::remove_cvref_t<decltype(c.formID)>, RE::FormID>;
            requires std::same_as<std::remove_cvref_t<decltype(c.delta)>, int32_t>;
        },
        "Registry change event must expose formID (RE::FormID), name, delta (int32_t)");

    // Teardown guard — see Config::TEARDOWN_MIN_DROPS. The IsWorldLoaded gate in
    // OnUpdate is the primary defence and should mean this never fires; it stays
    // because that gate infers "unloading" from UI and 3D state, and a window it
    // does not cover would land here, silently, as training data.
    //
    // Suppresses the REWARDS only. The lock-break below and the dirty-page return
    // still run: if this was NOT a teardown but a real bulk strip (arrest, quest
    // script), skipping them leaves SlotLocker pinning items the player no longer
    // owns and nothing to force the recompute that would drop them — the
    // GameState hash excludes inventory. Both are harmless during an actual
    // teardown, where the pipeline is reset on the next load anyway.
    //
    // Counts are already written by RefreshCounts above, deliberately: the items
    // reappear as delta > 0 on the next real scan, which the loop below ignores,
    // so the registry self-heals without a second code path.
    const size_t drops = static_cast<size_t>(std::count_if(
        changes.begin(), changes.end(), [](const auto& c) { return c.delta < 0; }));
    const bool teardown =
        drops >= Config::TEARDOWN_MIN_DROPS &&
        static_cast<float>(drops) >= static_cast<float>(liveCount) * Config::TEARDOWN_DROP_RATIO;
    if (teardown) {
        logger::warn("[{}] Teardown guard: {} of {} live stacks decreased in one scan — "
                     "rewards suppressed"sv, tag, drops, liveCount);
    }

    for (const auto& change : changes) {
        if (change.delta >= 0) {
            continue;
        }

        // Item left inventory (consumed/dropped/sold) — break any slot lock
        // pinning it. Otherwise SlotLocker holds the FormID until its timer
        // expires and re-pins it through the recompute the caller triggers,
        // leaving a recommendation for an item the player no longer owns.
        // Gone or merely one fewer: a combat lock holds through the second.
        Slot::SlotLocker::GetSingleton().OnItemUsed(change.formID, /*respectActivationLock=*/true,
            StillCarried(inventory, change.formID) ? Slot::SlotLocker::UseKind::Used
                                                   : Slot::SlotLocker::UseKind::Gone);

        if (teardown) {
            continue;  // no reward, and no per-item log line for ~70 phantom drops
        }

        if (!IsConsumption(change.formID, change.delta)) {
            logger::debug("[{}] Left inventory (drop/sell/store), no reward: {} x{}"sv,
                tag, change.name, -change.delta);
            continue;
        }
        logger::debug("[{}] Consumed: {} x{}"sv, tag, change.name, -change.delta);
        HandleConsumption(change.formID, change.name, -change.delta);
    }

    return !changes.empty();
}

// =============================================================================
// STAGE 1: SUBSYSTEM UPDATES
// =============================================================================
// Tick time-dependent subsystems: state sensors, candidate cooldowns,
// override hysteresis.

static void UpdateSubsystems(float deltaSeconds, float deltaMs)
{
    Huginn_ZONE_NAMED("Update::Subsystems");

    State::StateManager::GetSingleton().Update(deltaMs);

    // Timer-driven subsystems whose expirations change what should be displayed
    // but produce no state delta: each reports lapses and we force one pipeline
    // run. Without this, expired cooldowns/wildcards/latches/locks linger
    // on-screen while the skip gate holds the pipeline idle.
    bool forcePipelineRun = false;

    {
        Huginn_ZONE_NAMED("CandidateGenerator::Update");
        // Cooldown expiry: the item becomes recommendable again
        forcePipelineRun |= Candidate::CandidateGenerator::GetSingleton().Update(deltaSeconds);
    }

    if (g_utilityScorer) {
        Huginn_ZONE_NAMED("UtilityScorer::Update");
        // Wildcard expiry: the exploration slot reverts to the ranked pick
        forcePipelineRun |= g_utilityScorer->Update();
        // R8.1 (0.23.55): no combat transition to hand on. The legacy potion
        // multiplier's own timer is gone; it reads the combat_onset clock
        // (NeedSensorState::combatStartAt) through the pipeline.
    }

    {
        Huginn_ZONE_NAMED("OverrideManager::Update");
        // Hysteresis latch crossing min-duration: deactivation becomes possible
        forcePipelineRun |= Override::OverrideManager::GetSingleton().Update(deltaMs);
    }

    {
        Huginn_ZONE_NAMED("SlotLocker::Update");
        // Combat first: entering it switches new locks to fCombatLockDurationMs,
        // leaving it turns combat locks back into normal ones (and may free
        // some, when normal locking is off).
        // The game's flag, unless no enemy has been tracked for
        // fCombatNoEnemyReleaseSec (it can stay up for minutes after the last
        // kill). Single-threaded: UpdateSubsystems runs on the update thread.
        static Core::CombatPresence s_combatPresence;
        auto& stateMgr = State::StateManager::GetSingleton();
        auto& locker = Slot::SlotLocker::GetSingleton();
        const bool lockCombat = s_combatPresence.Update(stateMgr.IsInCombat(),
            stateMgr.GetEnemyCount() > 0, deltaSeconds, locker.GetConfig().combatNoEnemyReleaseSec);
        forcePipelineRun |= locker.SetInCombat(lockCombat);
        // Lock expiry: decay wall-clock (not just on pipeline-active ticks) and
        // let the freed slot's content swap immediately
        forcePipelineRun |= Slot::SlotLocker::GetSingleton().Update(deltaMs);
    }

    {
        Huginn_ZONE_NAMED("Remembrance::Update");
        // A hold starting (the press's equip landed) or running out
        forcePipelineRun |= Slot::Remembrance::GetSingleton().Update(
            deltaMs, RE::PlayerCharacter::GetSingleton());
    }

    if (forcePipelineRun) {
        Slot::SlotAllocator::GetSingleton().MarkPageDirty();
    }
}

// =============================================================================
// STAGE 2: REGISTRY MAINTENANCE
// =============================================================================
// Timer-driven reconciliation and delta scans for all four registries.
// Consumption events are published here when item/scroll counts drop.

static void MaintainRegistries(RE::PlayerCharacter* player,
                               std::chrono::steady_clock::time_point now)
{
    Huginn_ZONE_NAMED("Update::Registries");

    // Spell registry
    if (g_spellRegistry) {
        if (g_registryTimers.spellReconcile.CheckAndReset(now, Config::SPELL_RECONCILE_INTERVAL_MS)) {
            Huginn_ZONE_NAMED("SpellRegistry::Reconcile");
            g_spellRegistry->ReconcileSpells(player);
        }
        if (!g_spellRegistry->IsLoading() &&
            g_registryTimers.spellFavorites.CheckAndReset(now, Config::SPELL_FAVORITES_REFRESH_INTERVAL_MS)) {
            Huginn_ZONE_NAMED("SpellRegistry::RefreshFavorites");
            g_spellRegistry->RefreshFavorites(player);
        }
    }

    // Item + Scroll delta scans (500ms, same interval) share ONE inventory pass.
    // A single GetInventorySafe with a combined filter feeds both registries —
    // each ignores the other's form types — mirroring the weapon block's
    // shared-query pattern below. Reconciles (30s) stay in their own blocks.
    //
    // In steady state both delta timers share a baseline and fire on the same
    // tick, so this reliably saves one traversal per window. If the item registry
    // is IsLoading() for some ticks while scroll keeps firing, the two timers can
    // desync and temporarily degrade back to two scans per window until they
    // realign — a transient post-load perf edge case, not a correctness issue.
    //
    // 0.24.62: an item or scroll that ARRIVED (the container-change sink,
    // core/InventoryArrival.h) makes the scan also register the forms it finds
    // untracked -- the scan only follows known forms' counts -- so a new
    // potion or scroll is a candidate within 500 ms, not at the 30 s
    // reconcile. PlanDeltaScan: the scan's own timer, or an arrival past the
    // spacing (the same 500 ms: no extra walk); any scan takes the flag first.
    {
        const auto msSince = [&](const Huginn::Util::IntervalTimer& t) {
            return static_cast<std::int64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now - t.lastRun).count());
        };
        const auto itemPlan = g_itemRegistry && !g_itemRegistry->IsLoading()
            ? Core::InventoryArrival::PlanDeltaScan(
                  g_registryTimers.itemDelta.IsDue(now, Config::ITEM_COUNT_REFRESH_INTERVAL_MS),
                  g_itemRegistry->ArrivalRequested(), msSince(g_registryTimers.itemDelta))
            : Core::InventoryArrival::ScanTickPlan{};
        const auto scrollPlan = g_scrollRegistry
            ? Core::InventoryArrival::PlanDeltaScan(
                  g_registryTimers.scrollDelta.IsDue(now, Config::ITEM_COUNT_REFRESH_INTERVAL_MS),
                  g_scrollRegistry->ArrivalRequested(), msSince(g_registryTimers.scrollDelta))
            : Core::InventoryArrival::ScanTickPlan{};
        const bool itemDeltaDue = itemPlan.scan;
        const bool scrollDeltaDue = scrollPlan.scan;
        // Taken BEFORE the walk: an arrival during it asks again.
        const bool itemRegisterNew = itemPlan.takeArrival && g_itemRegistry->TakeArrivalRequest();
        const bool scrollRegisterNew = scrollPlan.takeArrival && g_scrollRegistry->TakeArrivalRequest();

        if (itemDeltaDue || scrollDeltaDue) {
            Huginn_ZONE_NAMED("Inventory::DeltaScan");
            auto inventory = Util::GetInventorySafe(player, [](RE::TESBoundObject& obj) {
                return obj.Is(RE::FormType::AlchemyItem) || obj.Is(RE::FormType::SoulGem) ||
                       obj.Is(RE::FormType::Scroll) || obj.Is(RE::FormType::Light);
            });

            // Any inventory count change can invalidate the current widget — a
            // consumed/dropped item must leave it, a new item may belong on it.
            // The GameState hash excludes inventory, so without an explicit signal
            // the pipeline never recomputes while the player is otherwise idle.
            bool inventoryChanged = false;

            // The teardown guard's denominator is LIVE entries, not EntryCount():
            // only a stack with count > 0 can produce a decrease, and zero-count
            // entries linger until ReconcileItems prunes them on a 30 s timer. A
            // stale tail would push a real teardown under the ratio — defeating
            // the guard in exactly the case it exists for. Counted per registry
            // because ForEachItem / ForEachScroll are two names for the same
            // protected FormRegistry::ForEachEntry.
            if (itemDeltaDue) {
                // 0.24.63: the hands' poisons before this scan's drops, so a
                // poison applied from a menu pairs with its count drop.
                Learning::MenuPoisonTracker::ObserveHands(player);
                size_t liveItems = 0;
                g_itemRegistry->ForEachItem(
                    [&](const auto& e) { if (e.count > 0) ++liveItems; });
                inventoryChanged |= ProcessInventoryChanges(
                    *g_itemRegistry, "ItemRegistry"sv, player, inventory, liveItems, itemRegisterNew);
                g_registryTimers.itemDelta.Reset(now);
                // The menu poisons this scan paired with a weapon: outside picks.
                Learning::MenuPoisonTracker::Resolve();
            }
            if (scrollDeltaDue) {
                size_t liveScrolls = 0;
                g_scrollRegistry->ForEachScroll(
                    [&](const auto& e) { if (e.count > 0) ++liveScrolls; });
                inventoryChanged |= ProcessInventoryChanges(
                    *g_scrollRegistry, "ScrollRegistry"sv, player, inventory, liveScrolls, scrollRegisterNew);
                g_registryTimers.scrollDelta.Reset(now);
            }

            // Force one recompute so count==0 items drop from candidates and the
            // widget refreshes even when no GameState field changed. Reuses the
            // existing "page dirty" force-recompute path (as Wheeler-close does).
            // Torches ride the item scan but are not items: a count change is
            // not a consumption (a torch burns out; equipping does not use one).
            if (itemDeltaDue && g_itemRegistry->ConsumeTorchesChanged()) {
                inventoryChanged = true;
                // A torch dropped or burned out: break its lock, as
                // ProcessInventoryChanges does for an item that leaves.
                for (const auto formID : g_itemRegistry->ConsumeTorchDecreases()) {
                    Slot::SlotLocker::GetSingleton().OnItemUsed(formID, /*respectActivationLock=*/true,
                        StillCarried(inventory, formID) ? Slot::SlotLocker::UseKind::Used
                                                        : Slot::SlotLocker::UseKind::Gone);
                }
            }
            if (inventoryChanged) {
                Slot::SlotAllocator::GetSingleton().MarkPageDirty();
            }
        }
    }

    // Item registry — full reconcile (30s); delta scan handled in the combined block above
    if (g_itemRegistry && !g_itemRegistry->IsLoading()) {
        if (g_registryTimers.itemReconcile.CheckAndReset(now, Config::ITEM_RECONCILE_INTERVAL_MS)) {
            Huginn_ZONE_NAMED("ItemRegistry::Reconcile");
            g_itemRegistry->ReconcileItems(player);
        }
    }

    // Weapon registry — shared EquippedWeapons query between charge + reconcile
    if (g_weaponRegistry) {
        if (g_weaponRegistry->IsLoading()) {
            static bool warnedAboutLoading = false;
            if (!warnedAboutLoading) {
                logger::warn("[WeaponRegistry] Stuck in loading state - reconciliation blocked"sv);
                warnedAboutLoading = true;
            }
        } else {
            bool needsCharge = g_registryTimers.weaponCharge.IsDue(now, Config::WEAPON_REFRESH_INTERVAL_MS);
            // A weapon that just left the inventory (WeaponDepartureListener)
            // reconciles now, not at the next 30 s tick.
            // 0.24.62: one that just ARRIVED (or ammo of a type not tracked)
            // reconciles now too, unless a weapon reconcile ran less than
            // kArrivalSpacingMs ago by the timer's stamp (core/
            // InventoryArrival.h PlanWeaponTick): the reconcile adds it, the
            // page is marked dirty below, and this tick's pipeline gathers it.
            // Any reconcile takes the arrival flag, BEFORE the scan, so an
            // arrival during it asks again.
            const auto weaponPlan = Core::InventoryArrival::PlanWeaponTick({
                .departureRequested = g_weaponRegistry->TakeReconcileRequest(),
                .arrivalPending = g_weaponRegistry->ArrivalRequested(),
                .msSinceReconcile = static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - g_registryTimers.weaponReconcile.lastRun).count()),
                .intervalDue = g_registryTimers.weaponReconcile.IsDue(now, Config::WEAPON_RECONCILE_INTERVAL_MS),
            });
            if (weaponPlan.takeArrival) {
                (void)g_weaponRegistry->TakeArrivalRequest();
            }
            bool needsReconcile = weaponPlan.reconcile;
            if (needsCharge || needsReconcile) {
                Huginn_ZONE_NAMED("WeaponRegistry::Refresh");
                auto equipped = [&] {
                    Huginn_ZONE_NAMED("EquippedWeapons::Query");
                    return Huginn::Weapon::EquippedWeapons::Query(player);
                }();
                // Collected across both refreshes below, then acted on once:
                // a stack that left inventory must stop holding its slot, and
                // the pipeline has to be told to look, because nothing about
                // inventory reaches the GameState hash the skip gate reads.
                std::vector<Huginn::Weapon::WeaponRegistry::DepartedStack> departed;
                // Plain stacks that gained a uniqueID (core/StackIdentity.h):
                // not departures, re-pointed below.
                std::vector<Huginn::Core::StackUpgrade> upgraded;
                bool weaponSetChanged = false;

                if (needsCharge) {
                    // 2 Hz: the only path that notices a quiver hitting zero
                    // between reconciles.
                    g_weaponRegistry->RefreshCharges(equipped, &departed);
                    g_registryTimers.weaponCharge.Reset(now);
                    weaponSetChanged |= !departed.empty();
                }
                if (needsReconcile) {
                    // 30 s, or at once on a departure or arrival request: the
                    // pass that actually removes a dropped, sold or stashed
                    // weapon and adds one picked up, bought or taken. Its
                    // return value counts adds, removes and
                    // favorite changes — every one of which changes what belongs
                    // on the widget, and was until now discarded.
                    weaponSetChanged |=
                        g_weaponRegistry->ReconcileWeapons(equipped, &departed, &upgraded) > 0;
                    g_registryTimers.weaponReconcile.Reset(now);
                    // The first detailed pass after a load opens the
                    // wheel-page filter (display/WheelUidFilter.h): re-allocate
                    // even when the reconcile itself changed nothing.
                    weaponSetChanged |= g_weaponRegistry->TakeInstanceDetailArrived();
                }

                // Break any lock still pinning a stack the player no longer owns,
                // then force one recompute. Named per stack: a slot holding the
                // player's other copy of the same form keeps its lock, which is
                // the whole reason the registry reports stacks rather than forms.
                //
                // respectActivationLock=false, where the item/scroll scan above
                // passes true, because the two are not the same event. There, an
                // activation lock is exactly the case to protect: the player drank
                // the potion they just activated, and the 10 s hold is deliberate.
                // Here the form has LEFT the inventory — a weapon activated and
                // then dropped, sold or stashed would otherwise hold its slot for
                // the rest of the hold, refusing every press (EquipManager) and
                // showing something the player cannot use. A departure is not a use.
                //
                // Exact-stack (OnStackDeparted): a departed (form, 0) is the
                // PLAIN stack, so a lock on the tempered copy of the same form
                // survives. Ammo has no instances (every record and every lock
                // is uid 0), so for it this is the form-wide release it was.
                for (const auto& stack : departed) {
                    Slot::SlotLocker::GetSingleton().OnStackDeparted(stack.formID, stack.uniqueID);
                }
                // A plain stack that gained its uniqueID keeps its keys: the
                // locks and the allocator's seats that named (form, 0) now
                // name (form, N), so nothing moves and no lock lets go.
                for (const auto& up : upgraded) {
                    if (up.newUniqueID == 0) continue;   // several carried: nothing to point at
                    Slot::SlotLocker::GetSingleton().RekeyStack(up.formID, up.newUniqueID);
                    Slot::SlotAllocator::GetSingleton().RekeyStack(up.formID, up.newUniqueID);
                }
                if (weaponSetChanged) {
                    Slot::SlotAllocator::GetSingleton().MarkPageDirty();
                }
            }
        }
    }

    // Scroll registry — full reconcile (30s); delta scan handled in the combined block above
    if (g_scrollRegistry) {
        if (g_registryTimers.scrollReconcile.CheckAndReset(now, Config::ITEM_RECONCILE_INTERVAL_MS)) {
            Huginn_ZONE_NAMED("ScrollRegistry::Reconcile");
            g_scrollRegistry->ReconcileScrolls(player);
        }
    }

    // Apparel registry (#65) — reconcile only, on the same 30s interval. There is
    // no delta scan: gear is not consumed, so there is no consumption event to
    // detect. The reconcile is a no-op until extraLists stabilize
    // (ApparelRegistry.h). Armour reaching the inventory (0.24.64) runs one,
    // spaced from the last; not before they stabilize, where it would push back
    // the load's primed one.
    // Armour leaving the inventory requests one at once (ApparelWornListener):
    // a worn ring dropped or sold fires its unequip BEFORE it leaves, so the
    // worn flag alone would offer a ring the player no longer has.
    if (g_apparelRegistry) {
        const bool requested = g_apparelRegistry->TakeReconcileRequest();
        const bool arrived = Util::IsExtraListStable() &&
            Core::InventoryArrival::ArrivalDue(g_apparelRegistry->ArrivalRequested(),
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - g_registryTimers.apparelReconcile.lastRun).count());
        if (arrived) {
            g_apparelRegistry->TakeArrivalRequest();   // before the scan: an arrival during it asks again
            g_registryTimers.apparelReconcile.Reset(now);
        }
        const bool due = g_registryTimers.apparelReconcile.CheckAndReset(now, Config::ITEM_RECONCILE_INTERVAL_MS);
        if (requested || arrived || due) {
            Huginn_ZONE_NAMED("ApparelRegistry::Reconcile");
            g_apparelRegistry->ReconcileApparel();
            // Whatever the count: a put-back's worn flag may be what changed.
            if (requested || arrived) {
                Slot::SlotAllocator::GetSingleton().MarkPageDirty();
            }
        }
    }
}

// =============================================================================
// STAGE 3: PIPELINE EXECUTION
// =============================================================================
// Skip-check + pipeline run. Returns early if state is unchanged and no
// page was cycled.

/// 0.24.30: held items mapped per tick (LiveValues::ApplyPending).
static constexpr std::size_t kHeldItemsPerTick = 4;

static void RunPipelineIfNeeded(float deltaMs, RE::PlayerCharacter* player,
                                std::chrono::steady_clock::time_point now)
{
    // Covers the skip-check (Wheeler close, dirty flags, cache timestamp
    // refresh); RunPipeline has its own zone for the actual pipeline.
    Huginn_ZONE_NAMED("Update::PipelineCheck");

    // Process deferred Wheeler close BEFORE checking page-changed flag.
    // If the wheel truly closed, this sets MarkPageDirty() for us.
    Wheeler::WheelerClient::GetSingleton().CheckPendingWheelClose();

    auto& stateManager = State::StateManager::GetSingleton();
    bool stateChanged = stateManager.DidLastUpdateChangeState();

    // The equipped ammo count is not a GameState hash dimension, so firing an
    // arrow passes the outer gate on stateChanged and is then dropped by
    // CheckHashSkip -- which is why a quiet scene could hold the widget at [9]
    // while the game's own HUD read 6. Same treatment the inventory delta scan
    // gets for the same reason: force one recompute.
    //
    // Before PeekPageChanged, so the flag this sets is seen on THIS tick rather
    // than the next one.
    if (stateManager.ConsumeAmmoCountChanged()) {
        Slot::SlotAllocator::GetSingleton().MarkPageDirty();
    }
    // 0.24.71: the weapon's poison coat, for the weapon_poisoned filter: the
    // same reason, the same treatment.
    if (stateManager.ConsumeWeaponCoatChanged()) {
        Slot::SlotAllocator::GetSingleton().MarkPageDirty();
    }

    // 0.24.30: LiveValues' hand-over (the items' numbers as the player has
    // them, ~230 after a load) is mapped here, a few a tick, before the gate:
    // a quiet scene drains it without the pipeline gathering state every
    // tick, and a run is forced only when the held grading changed (the page
    // marked dirty, as for the ammo count above). Each item read maps its
    // form (milliseconds in Debug); one seen before costs nothing.
    if (Effect::LiveValues::HasWork() && Effect::LiveValues::ApplyPending(kHeldItemsPerTick)) {
        Slot::SlotAllocator::GetSingleton().MarkPageDirty();
    }

    bool pageChanged = Slot::SlotAllocator::GetSingleton().PeekPageChanged();

    // The pipeline must also run with no sensor delta at all when
    // NeedsForcedRun() says so: state the GameState hash cannot see -- the
    // need signature moved a 0.05 step since the last run (R8.3: a damage sum
    // decaying, a timer, a continuous need; it replaced the elemental window
    // here), a fall, a pending reason downgrade (#62), a learner update, a
    // combat challenger's wait maturing (0.24.29). CheckHashSkip consults the same list, but it never gets the chance if
    // this gate returns first, and a static scene is precisely where a held
    // label needs ticks to expire on.
    //
    // Anything that must survive a quiet scene belongs in NeedsForcedRun(), not
    // as another term here.
    if (!stateChanged && !pageChanged &&
        !Pipeline::PipelineCoordinator::GetSingleton().NeedsForcedRun()) {
        Learning::PipelineStateCache::GetSingleton().RefreshTimestamp();
        return;
    }

    if (g_utilityScorer && g_stateEvaluator && g_spellRegistry && !g_spellRegistry->IsLoading()) {
        if (pageChanged) {
            // Clear the flag; pageChanged above already holds its value.
            static_cast<void>(Slot::SlotAllocator::GetSingleton().ConsumePageChanged());
        }
        Pipeline::PipelineCoordinator::GetSingleton().RunPipeline(
            deltaMs, player, now, pageChanged);
    }
}

// =============================================================================
// UPDATE LOOP ENTRY POINT
// =============================================================================

// Is the player in a world we may safely read?
//
// PlayerCharacter::GetSingleton() stays non-null through a quit-to-main-menu, so
// a null check is NOT a liveness test. The actor's container is freed while the
// menu transition runs, and MaintainRegistries walks that container 2x/second:
// GetInventorySafe's base-container pass faulted on a freed ContainerObject
// (EXCEPTION_ACCESS_VIOLATION in TESForm::Is, 2026-08-17). The tick before the
// crash reported the whole inventory as consumed, for the same reason.
//
// Three signals, cheapest first. LoadingMenu and MainMenu cover the deliberate
// transitions; Get3D() covers the window between teardown starting and any menu
// appearing, which is where the observed crash landed. Get3D() is also null
// during ordinary cell loads — which is equally a moment not to be reading the
// inventory, so the over-broad case is the correct behaviour, not a cost.
static bool IsWorldLoaded(RE::PlayerCharacter* player)
{
    auto* ui = RE::UI::GetSingleton();
    if (!ui) return false;
    if (ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) return false;
    if (ui->IsMenuOpen(RE::MainMenu::MENU_NAME)) return false;
    return player->Get3D() != nullptr;
}

// THREADS (Tracy traces trace09-10-2026 and trace04-10-2026, read 2026-10-09;
// every count and time below is trace09's unless marked "trace04"; the
// decision is roadmap R8, "Which thread runs the update loop"). Two callers,
// both under UpdateHandler's m_mutex, so no two ticks overlap:
//   - UpdateHandler's InputEvent sink (ProcessEvent -> DoUpdate), the usual
//     driver;
//   - UpdateHandler::ForceUpdate -> DoUpdate, on the caller's thread: `hg
//     refresh` and `hg recs` (ConsoleCommands.cpp) and the test harness's
//     recommendation dump (TestHarness.cpp, from an SKSE task).
// Which thread a sink-driven tick runs on:
//   - in gameplay, one of a pool of six rotating game job threads;
//   - in paused menus and the main menu, the main thread. The loop DOES run
//     while a pausing menu is open (5,501 main-thread ticks in hook gaps),
//     and a few ticks run on the main thread in the ~0.3 s before many door
//     loads;
//   - during a load, every tick runs on a loading-screen thread, about 9 a
//     second through each load, the startup load before the main menu
//     included, concurrently with the main thread's load. Most do little:
//     UpdateHandler::ProcessEvent runs InputHandler's ProcessButton and
//     Update, then this returns at IsWorldLoaded after its UI reads (1,289
//     of 1,304 ticks; trace04: 3,742 of 3,768). In 15 of 18 game loads
//     (about 12 of them door or fast-travel loads, plus 2 likely LoreRim
//     defeat teleports) one of them is a full tick, RunPipeline and
//     Inventory::DeltaScan included (trace04: 26 full ticks, one load with
//     two).
// No job tick overlapped a main-thread zone (0 of 22,047). Job ticks end a
// flat ~2 ms before the main thread's player update finishes, whatever their
// length, so the main thread appears to wait for them; that is inferred, not
// proven (the hook's zone opens after the original update returns, so an
// overlap with the very start of the update body is not excluded).
// SKSE tasks: on the main thread at the main menu (traced: EffectCatalog::Read
// at 204 s); on job threads in gameplay (seen by an earlier verifier round,
// 9-implementation-map.md:62; not in a Tracy trace).
void OnUpdate(float deltaSeconds)
{
    if (g_updateSystemFailed.load(std::memory_order_acquire)) {
        static auto lastWarning = std::chrono::steady_clock::now();
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::minutes>(now - lastWarning).count() >= 1) {
            logger::warn("[Huginn] Update system is in degraded mode - handler registration failed"sv);
            lastWarning = now;
        }
        return;
    }

    SCOPED_TIMER("MainUpdate");
    Huginn_ZONE_NAMED("OnUpdate");

    auto now = std::chrono::steady_clock::now();

    auto* player = RE::PlayerCharacter::GetSingleton();
    if (!player) return;

    // Suspend the WHOLE tick, not just the inventory scan: StateManager's polls
    // read the same dying actor, and the subsystem timers have nothing to
    // measure while the world is gone. Logged as a transition (both edges), per
    // the logging principles — a load screen must not produce a line per tick.
    {
        static bool wasLoaded = true;
        const bool loaded = IsWorldLoaded(player);
        if (loaded != wasLoaded) {
            logger::info("[Huginn] Pipeline {}"sv, loaded ? "resumed"sv : "suspended (world unloaded)"sv);
            wasLoaded = loaded;

            if (loaded) {
                // Two things stop advancing while suspended and must not be
                // carried across the gap.
                //
                // PipelineStateCache's timestamp is only refreshed from the
                // pipeline stage, which is skipped — so it now reads as stale by
                // the length of the whole load screen. The delta timer was never
                // reset either, so the very next MaintainRegistries call this
                // same tick is guaranteed due. An outside equip made right after
                // the gap would otherwise be skipped as "stale cache".
                Learning::PipelineStateCache::GetSingleton().RefreshTimestamp();

                // Slot locks are wall-clock timers that stopped decaying, and
                // what they pin describes the world from before the gap.
                //
                // Redundant on the save-load path — ResetPipelineSubsystems()
                // in Globals.cpp already clears them, so a resumed game logs
                // "Reset complete" twice. Kept for the path that has no such
                // cover: a cell transition suspends the tick (Get3D() is null
                // through a load door) but fires no kPostLoadGame, so nothing
                // else runs. Reset() is idempotent, so the overlap costs one
                // log line per load.
                Slot::SlotLocker::GetSingleton().Reset();
                Slot::Remembrance::GetSingleton().Reset();
            }
        }
        if (!loaded) return;
    }

    // A kShow RE::UI never answered leaves the widget gone for good; warn
    // once per kShow, with a dump of RE::UI's view of the menu (diagnostic).
    UI::IntuitionMenu::CheckPendingShow();

    // The learner's play clock (memory with a useful life): loaded, unpaused
    // play only -- an open inventory or journal does not age what was learned.
    // deltaSeconds is already clamped to 1 s after an alt-tab.
    // R8.2: it drives the choice learner's b battery.
    if (g_choiceLearner) {
        auto* ui = RE::UI::GetSingleton();
        if (ui && !ui->GameIsPaused()) {
            g_choiceLearner->AdvancePlayTime(deltaSeconds);
        }
    }
    // The forget sweep runs here, at most once a minute of play.
    if (g_choiceLearner) g_choiceLearner->MaybeForgetFaded();

    float deltaMs = deltaSeconds * 1000.0f;

    UpdateSubsystems(deltaSeconds, deltaMs);
    MaintainRegistries(player, now);
    // 0.24.14: spells the reconcile just added in play -> the discovery boost
    // (before this tick's pipeline, which then reads the boost).
    Learning::Discovery::ForwardLearnedSpells();

    // The need vector, every tick, for the choice score (R8.3). Reads the
    // state the polls just wrote; its signature is a skip-gate term
    // (PipelineCoordinator::GatherState reads NeedMonitor::LatestSignatureHash).
    Needs::NeedMonitor::GetSingleton().Tick(now);

    // 0.24.64: the skills held and the armour skill gear took off
    // (core/SkillGear.h, core/GearPutBack.h). Their 2 s is a timer no sensor
    // sees, so it asks for the run.
    if (g_apparelRegistry) {
        if (const auto live = Needs::NeedMonitor::GetSingleton().Latest();
            live && g_apparelRegistry->TickSkillGear(Core::SkillGear::InHand(live->vector.value))) {
            Slot::SlotAllocator::GetSingleton().MarkPageDirty();
        }
    }

    // R4: the selection log v3 -- this tick's cross-features for the eligible
    // candidates, the need episodes ("nothing pressed"). Logging only: it
    // reads the needs and the last pipeline run, and opens no gate.
    Learning::SelectionLogV3::Tick(now);

    // Confirm or drop pending player selections whose window has run out.
    // AFTER the inventory scan, deliberately: the loop can go a second or more
    // without a tick (the "Clamped deltaSeconds" lines), so on the first tick
    // back a consumable's deadline and its count drop can arrive together --
    // the scan must confirm it before the deadline can expire it. (It does
    // run while a pausing menu is open: see THREADS above OnUpdate.)
    // Reading what the player has equipped happens on the tick's thread: a
    // job thread in gameplay, the main thread in menus; no job tick was seen
    // overlapping the main thread (THREADS above OnUpdate).
    Learning::SelectionTracker::GetSingleton().Update();
    // R4: ended need episodes are judged after the confirmations above.
    Learning::SelectionLogV3::TickAfterSelections(now);
    RunPipelineIfNeeded(deltaMs, player, now);

    // Soak telemetry: record whole-tick cost and emit the periodic heartbeat.
    const float tickMs = std::chrono::duration<float, std::milli>(
        std::chrono::steady_clock::now() - now).count();
    Telemetry::SoakMetrics::GetSingleton().RecordTick(tickMs, now);
}
