#pragma once

#include "core/SignatureDedup.h"
#include "util/ExtraListStability.h"

#include <optional>

namespace Huginn::Util
{
    // =============================================================================
    // SAFE INVENTORY ACCESS (v0.13.x)
    // =============================================================================
    // Drop-in replacement for TESObjectREFR::GetInventory() that handles duplicate
    // entries in the inventory changes list. Some mod setups (e.g. LoreRim) can
    // produce duplicate TESBoundObject* entries, which causes an assertion failure
    // in CommonLibSSE-NG's GetInventory() (TESObjectREFR.cpp:339, `it.second`).
    //
    // This reimplements the same logic with try_emplace instead of assert-guarded
    // emplace.
    //
    // DUPLICATE SEMANTICS: the first entry wins and later entries for the same
    // object are counted as nothing. That is what upstream does -- emplace keeps
    // the first and drops the rest -- and, more importantly, it is what the GAME
    // does, which is the number the player sees in their inventory menu.
    //
    // This helper used to SUM them, and that was a bug with a face on it. A
    // LoreRim player's Iron Sword (00012EB7, 2026-09-20): base container 1 from
    // starting gear, first changes entry -1 for having got rid of it, and a
    // duplicate entry saying +1. The engine answers 1 + (-1) = 0, and
    // `player.getitemcount 00012EB7` printed 0.00 while Huginn summed all three
    // to 1 and kept recommending a sword that did not exist. Equipping it left
    // an empty hand, and the "do you still hold this" guard in EquipWeapon could
    // not help, because it asks this function.
    //
    // RETIRE WHEN: CommonLibSSE-NG's TESObjectREFR::GetInventory() no longer
    // asserts on duplicate TESBoundObject* entries (the upstream assert at
    // TESObjectREFR.cpp:339 `it.second`). As of CommonLibSSE-NG v3.7.0 the assert
    // is still present; once a release tolerates duplicates, callers can switch
    // back to the stock GetInventory() and this helper can be deleted.
    // =============================================================================

    using InventoryItemMap = RE::TESObjectREFR::InventoryItemMap;

    // =============================================================================
    // ONE OBJECT'S COUNT (v0.21.11)
    // =============================================================================
    // How many of a single object a reference holds, by the SAME arithmetic
    // GetInventorySafe uses: the changes list is a set of deltas against the base
    // container, so an absolute count is base + delta and never the delta alone.
    //
    // This exists because the cheap thing -- reading countDelta straight out of
    // the entry -- is wrong in two directions and both of them reached the player
    // (StateManager_Equipment.cpp, fixed alongside this):
    //
    //   * Ammo they STARTED with. The base container holds it, so countDelta is
    //     how many they have SPENT. A vanilla character 5 arrows into a starting
    //     18 reads -5 while the quiver holds 13.
    //   * Ammo they have not touched at all has NO changes entry, and answering
    //     "0" for it calls a full quiver empty.
    //
    // Deliberately NOT PlayerCharacter::GetItemCount, which is the game's own
    // absolute count and would have been one call. Two reasons, in order: this
    // way the widget's number and WeaponRegistry's number come out of one
    // definition and cannot drift apart -- which is the bug shape #131 fixed
    // when the fast path summed duplicates and the reconcile did not -- and
    // GetItemCount's near-namesake RE::InventoryChanges::GetItemCount crashed on
    // save-load and was bisected out in PR #41. They are different functions at
    // different addresses (19275/19701 against 15868/16047) and the crash says
    // nothing about the one on PlayerCharacter, but nothing here needs to find
    // out on a 10 Hz path.
    //
    // Duplicate and leveled semantics match GetInventorySafe exactly: the first
    // changes entry wins and the rest are ignored, and a leveled entry that came
    // from the changes list suppresses the base-container contribution.
    //
    // O(entryList) with an early exit, plus the base container, which for the
    // player is starting gear and small. Cheap enough for the equipment poll;
    // use GetInventorySafe when you want more than one form.
    inline std::int32_t GetItemCountSafe(RE::TESObjectREFR* ref,
                                        const RE::TESBoundObject* obj)
    {
        if (!ref || !obj) return 0;

        std::int32_t count = 0;
        bool leveledInChanges = false;

        // Phase 1: the delta, from the FIRST entry for this object.
        if (auto* invChanges = ref->GetInventoryChanges();
            invChanges && invChanges->entryList) {
            for (auto* entry : *invChanges->entryList) {
                if (!entry || entry->object != obj) continue;
                count = entry->countDelta;
                leveledInChanges = entry->IsLeveled();
                break;
            }
        }

        // Phase 2: what the base container contributes, unless Phase 1 found a
        // leveled entry -- see the note above.
        if (!leveledInChanges) {
            if (auto* container = ref->GetContainer()) {
                // kContinue, not kStop: a base container may list the same
                // object more than once (an ESP or patch splitting starting
                // gear), and GetInventorySafe's phase 2 sums every matching
                // entry. Stopping at the first one answered low for exactly
                // that case -- the two-definitions-drift-apart failure this
                // helper exists to prevent. The walk is the player's base
                // container, which is starting gear.
                container->ForEachContainerObject(
                    [&](RE::ContainerObject& a_entry) {
                        if (a_entry.obj == obj) {
                            count += a_entry.count;
                        }
                        return RE::BSContainer::ForEachResult::kContinue;
                    });
            }
        }

        // Callers treat this as a count and compare it against 0 to mean "none
        // left". A negative total means the deltas outran what we could see of
        // the base container, which is the phantom-Iron-Sword shape; answering
        // "none" for it is the safe reading.
        return count > 0 ? count : 0;
    }

    // One object's trail through a scan, kept only when it turned up in the
    // changes list more than once. See the summary log at the end of
    // GetInventorySafe for why these particular numbers.
    struct DuplicateTrail
    {
        RE::TESBoundObject* obj = nullptr;
        int32_t firstDelta = 0;    // countDelta of the entry that got there first
        int32_t extraDeltas = 0;   // summed countDelta of the 2nd..nth entries
        int32_t entries = 1;       // how many entries the list held for it
        int32_t extraLists = 0;    // summed extraList count across those entries
        int32_t baseCount = 0;     // what the base container contributed
        bool leveledSkip = false;  // base container skipped: entry is leveled
    };

    /// The inventory duplicate warning's dedup (below): one per process. A
    /// non-template inline function's function-local static is a single
    /// object in the whole program; statics inside the template
    /// GetInventorySafe<Filter> would be one per call site's filter lambda.
    /// True when the caller should log (a new form, or a changed signature).
    inline bool ShouldWarnDuplicate(RE::FormID formID, std::uint64_t signature)
    {
        static Core::SignatureDedup s_dedup;
        return s_dedup.ShouldWarn(formID, signature);
    }

    // `filter` must be a side-effect-free predicate: it may be invoked on entries
    // that are ultimately skipped (e.g. leveled base-container duplicates), so its
    // result must depend only on the object, not on call count or order.
    template <typename Filter>
    inline InventoryItemMap GetInventorySafe(RE::TESObjectREFR* ref, Filter&& filter)
    {
        InventoryItemMap results;
        if (!ref) return results;

        // Empty on every normal scan: an object appears once in the changes
        // list, and nothing is pushed here. Reserve nothing -- paying an
        // allocation on the 2 Hz path for a case that does not happen would be
        // the wrong trade.
        std::vector<DuplicateTrail> duplicates;

        // Phase 1: inventory changes (deltas from base container)
        auto* invChanges = ref->GetInventoryChanges();
        if (invChanges && invChanges->entryList) {
            for (auto& entry : *invChanges->entryList) {
                if (entry && entry->object && filter(*entry->object)) {
                    // BSSimpleList has no size(); walk it. Only reached for
                    // entries the filter kept, and only to describe duplicates.
                    int32_t lists = 0;
                    if (entry->extraLists) {
                        for (auto* extraList : *entry->extraLists) {
                            if (extraList) ++lists;
                        }
                    }

                    auto [it, inserted] = results.try_emplace(
                        entry->object,
                        std::make_pair(
                            entry->countDelta,
                            std::make_unique<RE::InventoryEntryData>(*entry)));
                    if (!inserted) {
                        // Duplicate — keep the first entry AND its count. The
                        // duplicate's delta is deliberately NOT added; see the
                        // note on duplicate semantics above the function.
                        const int32_t before = it->second.first;

                        auto trail = std::find_if(duplicates.begin(), duplicates.end(),
                            [&](const DuplicateTrail& t) { return t.obj == entry->object; });
                        if (trail == duplicates.end()) {
                            duplicates.push_back(DuplicateTrail{
                                entry->object, before, entry->countDelta, 2, lists, 0, false });
                        } else {
                            trail->extraDeltas += entry->countDelta;
                            trail->entries += 1;
                            trail->extraLists += lists;
                        }
                    }
                }
            }
        }

        // Phase 2: base container (static items defined in the ESP)
        // Mirrors CommonLibSSE-NG logic: skip leveled items already in inventory changes
        auto* container = ref->GetContainer();
        if (container) {
            container->ForEachContainerObject([&](RE::ContainerObject& a_entry) {
                if (!a_entry.obj || !filter(*a_entry.obj)) {
                    return RE::BSContainer::ForEachResult::kContinue;
                }
                // Single lookup reused for both the leveled-item skip (mirrors
                // CommonLibSSE-NG, which ignores leveled entries already present
                // from Phase 1) and the count merge.
                auto it = results.find(a_entry.obj);
                if (it != results.end()) {
                    auto trail = std::find_if(duplicates.begin(), duplicates.end(),
                        [&](const DuplicateTrail& t) { return t.obj == a_entry.obj; });

                    if (it->second.second && it->second.second->IsLeveled()) {
                        if (trail != duplicates.end()) {
                            trail->leveledSkip = true;
                        }
                        return RE::BSContainer::ForEachResult::kContinue;  // leveled — skip
                    }
                    it->second.first += a_entry.count;
                    if (trail != duplicates.end()) {
                        trail->baseCount = a_entry.count;
                    }
                } else {
                    results.emplace(
                        a_entry.obj,
                        std::make_pair(
                            a_entry.count,
                            std::make_unique<RE::InventoryEntryData>(a_entry.obj, 0)));
                }
                return RE::BSContainer::ForEachResult::kContinue;
            });
        }

        // DIAGNOSTIC (2026-09-20): a LoreRim Iron Sword (00012EB7) is being
        // recommended and equipped while the player says it is not in their
        // inventory, and it is the ONLY object in a 13-minute log that appears
        // twice in the changes list -- 19 times, every scan.
        //
        // The line this replaces printed one duplicate's countDelta, which
        // cannot tell a real second stack from a phantom. These numbers can: the
        // first entry's delta and the rest separately (a +1 beside a -1 is a
        // cancellation the sum hides), how many entries and extraLists the list
        // held (a worn or tempered stack splits), what the base container added,
        // and the total every caller then acts on -- the registry, the candidate
        // filter and EquipWeapon's "do you still hold this" guard all read it.
        //
        // Deduped on the numbers, not fired per scan: this runs at 2 Hz and a
        // stable duplicate would otherwise be 2 lines a second. Delete this
        // block once the Iron Sword is understood.
        //
        // Process-wide (0.23.16): the scans run on rotating job threads, so a
        // thread_local map re-logged the same signature once per thread (8
        // identical lines in the LoreRim R3 session). One dedup for the whole
        // process, under a mutex (ShouldWarnDuplicate, above: outside this
        // template, so every call site shares it); only the dedup is shared --
        // `results` (what callers see) is untouched.
        if (!duplicates.empty()) {
            for (const auto& t : duplicates) {
                if (!t.obj) continue;
                const auto found = results.find(t.obj);
                const int32_t total = (found != results.end()) ? found->second.first : 0;

                const uint64_t signature =
                    (static_cast<uint64_t>(static_cast<uint32_t>(t.firstDelta)) << 32) ^
                    (static_cast<uint64_t>(static_cast<uint32_t>(t.extraDeltas)) << 16) ^
                    (static_cast<uint64_t>(static_cast<uint32_t>(total)) << 8) ^
                    (static_cast<uint64_t>(t.entries) << 4) ^
                    static_cast<uint64_t>(t.baseCount) ^
                    (t.leveledSkip ? 0x8000000000000000ull : 0ull);

                const RE::FormID formID = t.obj->GetFormID();
                if (!ShouldWarnDuplicate(formID, signature)) continue;  // unchanged, stay quiet

                logger::warn("[Inventory] {} ({:08X}) appears {}x in the changes list: "
                    "first={} ignored={} extraLists={} base={}{} -> callers see {}",
                    t.obj->GetName(), formID, t.entries, t.firstDelta, t.extraDeltas,
                    t.extraLists, t.baseCount, t.leveledSkip ? " (leveled, base skipped)" : "",
                    total);
            }
        }

        return results;
    }

    // =============================================================================
    // PLAYER-ENCHANTED WEAPON CAPACITY (v0.22.15)
    // =============================================================================
    // Capacity of a player-applied enchantment on a hand's worn stack
    // (ExtraEnchantment::charge), or 0 when the stack has none. A weapon the
    // player enchanted says nothing on its base form -- formEnchanting null,
    // amountofEnchantment 0, like a plain one -- so a check of the form alone
    // saw a plain sword: charge read n/a all session and no soul gem was
    // offered (Steel Sword of Embers, 2026-10-04), and the soul-gem key would
    // have found nothing to recharge.
    //
    // GetEquippedEntryData returns the hand's own entry; it is the call PR
    // #41's bisect cleared, and WeaponRegistry::RefreshCharges reads charge
    // through it the same way. The worn list is preferred, else the first.
    inline float WornEnchantmentCapacity(RE::PlayerCharacter* player, bool leftHand)
    {
        RE::InventoryEntryData* entry = player ? player->GetEquippedEntryData(leftHand) : nullptr;
        if (!entry || !entry->extraLists) {
            return 0.0f;
        }
        RE::ExtraDataList* worn = nullptr;
        for (auto* extraList : *entry->extraLists) {
            if (!extraList) continue;
            if (!worn) worn = extraList;
            if (extraList->HasType<RE::ExtraWorn>() || extraList->HasType<RE::ExtraWornLeft>()) {
                worn = extraList;
                break;
            }
        }
        const auto* xEnch = worn ? worn->GetByType<RE::ExtraEnchantment>() : nullptr;
        // Only an enchantment CAST on a hit has charge. A constant-effect one
        // is always on -- the Soul Sword's "Enduring Strikes: power attacks
        // cost 10% less stamina" carries a capacity field and showed no charge
        // bar in game, yet read 89.6% -> 83.3% here (2026-10-04 16:48).
        if (!xEnch || !xEnch->enchantment ||
            xEnch->enchantment->GetCastingType() == RE::MagicSystem::CastingType::kConstantEffect) {
            return 0.0f;
        }
        return static_cast<float>(xEnch->charge);
    }

    // The charge the worn stack of a hand's weapon holds (ExtraCharge, points),
    // or nullopt when it holds none or extra data must not be read now
    // (IsExtraListStable: a load in progress). Right after an equip it stands
    // in for the hand's charge actor value, which may still read 0
    // (core/HandCharge.h, 0.24.47; the record was seen current in hand and
    // after the weapon leaves a hand, 2026-12-01). No ExtraCharge: a weapon
    // never used, full. The worn list is preferred, else the first,
    // as WornEnchantmentCapacity.
    inline std::optional<float> WornStackCharge(RE::PlayerCharacter* player, bool leftHand)
    {
        if (!IsExtraListStable()) {
            return std::nullopt;
        }
        RE::InventoryEntryData* entry = player ? player->GetEquippedEntryData(leftHand) : nullptr;
        if (!entry || !entry->extraLists) {
            return std::nullopt;
        }
        RE::ExtraDataList* worn = nullptr;
        for (auto* extraList : *entry->extraLists) {
            if (!extraList) continue;
            if (!worn) worn = extraList;
            if (extraList->HasType<RE::ExtraWorn>() || extraList->HasType<RE::ExtraWornLeft>()) {
                worn = extraList;
                break;
            }
        }
        const auto* xCharge = worn ? worn->GetByType<RE::ExtraCharge>() : nullptr;
        if (!xCharge) {
            return std::nullopt;
        }
        return xCharge->charge;
    }

    // The poison coating a hand's weapon (ExtraPoison on its worn stack) and
    // the charges it has left (0.24.71, core/WeaponCoat.h); {0, 0} when the
    // stack has none or extra data must not be read now (IsExtraListStable).
    // The hand's own worn list is preferred (ExtraWorn for the right,
    // ExtraWornLeft for the left: two copies of one weapon, one per hand,
    // share an entry), then any worn one, then the first, as
    // MenuPoisonTracker's ReadHand.
    struct WornPoisonCoat
    {
        RE::FormID poison = 0;
        std::uint32_t charges = 0;
    };
    inline WornPoisonCoat WornPoison(RE::PlayerCharacter* player, bool leftHand)
    {
        if (!IsExtraListStable()) {
            return {};
        }
        RE::InventoryEntryData* entry = player ? player->GetEquippedEntryData(leftHand) : nullptr;
        if (!entry || !entry->extraLists) {
            return {};
        }
        RE::ExtraDataList* own = nullptr;
        RE::ExtraDataList* other = nullptr;
        RE::ExtraDataList* first = nullptr;
        for (auto* extraList : *entry->extraLists) {
            if (!extraList) continue;
            if (!first) first = extraList;
            const bool wornRight = extraList->HasType<RE::ExtraWorn>();
            const bool wornLeft = extraList->HasType<RE::ExtraWornLeft>();
            if (leftHand ? wornLeft : wornRight) {
                own = extraList;
                break;
            }
            if (!other && (wornLeft || wornRight)) other = extraList;
        }
        RE::ExtraDataList* xl = own ? own : other ? other : first;
        const auto* xPoison = xl ? xl->GetByType<RE::ExtraPoison>() : nullptr;
        if (!xPoison || !xPoison->poison) {
            return {};
        }
        return { xPoison->poison->GetFormID(), xPoison->count };
    }
}
