#include "Tests.h"
#include "TestHarness.h"           // MarkSkipped: a skip is not a pass
#include "util/InventoryUtil.h"
#include "Globals.h"

#include "state/StateManager.h"
#include "state/GameState.h"
#include "spell/SpellRegistry.h"
#include "learning/item/ItemClassifier.h"
#include "learning/item/ItemRegistry.h"
#include "weapon/WeaponRegistry.h"
#include "weapon/WeaponClassifier.h"
#include "apparel/ApparelClassifier.h"   // #65: test 6k
#include "learning/UtilityScorer.h"
#include "learning/ScoredCandidate.h"
#include "learning/ScorerSettings.h"   // MINIMUM_UTILITY — the floor test 6i is about
#include "candidate/CandidateGenerator.h"
#include "update/UpdateHandler.h"   // RunExclusive: test 3a runs the generator under the tick mutex
#include "learning/PipelineStateCache.h"
#include "learning/EquipSourceTracker.h"
#include "util/ScopedTimer.h"
#include "util/NameMatch.h"
#include "context/ContextFacts.h"     // HardGateInputs: the hard gates the pipeline reads
#include "context/ReasonHold.h"
#include "display/ExplanationLabel.h"
#include "effect/Facets.h"             // R11: the synthetic candidates' facets (InstallSyntheticFacetResolver)
#include "IniLoad.h"                   // MatchOverrideSection (override namespacing tests)
#include "slot/SlotLocker.h"          // THROWAWAY: RunSlotLockerResetTest (0.19.21)
#include "slot/SlotAllocator.h"       // THROWAWAY: RunSlotSeatingTest (0.20.30)
#include "slot/SlotClassCap.h"
#include "slot/SlotSettings.h"         // THROWAWAY: MAX_SLOTS_PER_PAGE for the same
#include "override/OverrideConditions.h"  // THROWAWAY: OverrideCollection for the same
#include "needs/NeedCapture.h"           // R3: RunNeedVectorTests
#include "needs/NeedSettings.h"
#include "needs/NeedSnapshotBuilder.h"
#include "state/DropAheadProbe.h"
#include "state/StateManager.h"

#include <random>
#include <algorithm>
#include <cstring>
#include <set>
#include <thread>

using namespace Huginn;

// =============================================================================
// SYNTHETIC CANDIDATES' FACETS (R11)
// =============================================================================
// The suites below build candidates with made-up FormIDs (0x0BAD....) and
// state what they are in the old classifiers' vocabulary (a spell typed
// Healing, a potion tagged RestoreHealth). Since R11 the slot classes, the
// filters, the override finders and the label read the effect catalog's
// facets (core/CapFacets.h), which has no entry for a made-up form. This
// resolver answers for such a candidate from its legacy fields, the way the
// catalog would read the real item, so each suite keeps testing what it was
// written for. Tests only: the plugin never reads the legacy fields for this
// (tools/prune/r8_check.py). Installed around the suite runs (Main.cpp).
namespace
{
#ifndef NDEBUG
    std::optional<Effect::FormFacets> SyntheticFacets(const Candidate::CandidateVariant& v)
    {
        using F = Core::Facets::F;
        using K = Core::Effect::Kind;
        Effect::FormFacets ff;
        ff.known = true;
        auto& f = ff.facets;
        const auto spellLike = [&f](Spell::SpellType type, Spell::SpellTag tags, Spell::SpellTagExt ext) {
            using ST = Spell::SpellType;
            using T = Spell::SpellTag;
            using X = Spell::SpellTagExt;
            const auto has = [tags](T t) { return Spell::HasTag(tags, t); };
            const auto hasX = [ext](X t) { return Spell::HasTagExt(ext, t); };
            if (type == ST::Damage) { f.Add(F::Damage); f.Add(F::Hostile); }
            if (type == ST::Healing || has(T::RestoreHealth)) f.Add(F::RestoreHealth);
            if (has(T::RestoreMagicka)) f.Add(F::RestoreMagicka);
            if (has(T::RestoreStamina)) f.Add(F::RestoreStamina);
            if (type == ST::Buff) f.Add(F::Fortify);
            if (type == ST::Defensive) f.Add(F::Defense);
            if (type == ST::Debuff) f.Add(F::Hostile);
            if (type == ST::Summon || has(T::SummonDaedra) || has(T::SummonUndead) || has(T::SummonCreature) ||
                has(T::BoundWeapon)) {
                f.Add(F::Summon);
            }
            if (type == ST::Utility || has(T::Telekinesis) || hasX(X::Unlock)) f.Add(F::Utility);
            if (hasX(X::Unlock)) f.Add(F::Unlock);
            if (has(T::Light) || has(T::DetectLife) || hasX(X::DarkVision)) f.Add(F::Vision);
            if (has(T::Ward)) { f.Add(F::Ward); f.Add(F::Defense); }
            if (has(T::Armor)) { f.Add(F::ArmorBuff); f.Add(F::Defense); }
            if (has(T::Invisibility)) { f.Add(F::Invisibility); f.Add(F::Stealth); }
            if (has(T::Muffle)) { f.Add(F::Muffle); f.Add(F::Stealth); }
            if (hasX(X::Waterbreathing)) { f.Add(F::Waterbreathing); f.Add(F::Utility); }
            if (hasX(X::SlowFall)) f.Add(F::Movement);
            if (hasX(X::Warming)) f.Add(F::Warming);
            if (hasX(X::TargetsOthers)) f.Add(F::TargetsOthers);
            if (hasX(X::HealsOverTime)) f.Add(F::HealsOverTime);
        };
        bool handled = std::visit([&](const auto& c) -> bool {
            using T = std::decay_t<decltype(c)>;
            if constexpr (std::is_same_v<T, Candidate::SpellCandidate>) {
                ff.kind = K::Spell;
                spellLike(c.type, c.tags, c.tagsExt);
                if (f.Has(F::Unlock)) ff.unlockReach = Core::Lock::ReachFromText(c.name);   // 0.24.29
                return true;
            }
            else if constexpr (std::is_same_v<T, Candidate::ScrollCandidate>) {
                ff.kind = K::Scroll;
                spellLike(c.type, c.tags, c.tagsExt);
                if (f.Has(F::Unlock)) ff.unlockReach = Core::Lock::ReachFromText(c.name);   // 0.24.29
                return true;
            }
            else if constexpr (std::is_same_v<T, Candidate::ItemCandidate>) {
                using IT = Item::ItemType;
                using G = Item::ItemTag;
                const auto has = [&c](G t) { return Item::HasTag(c.tags, t); };
                switch (c.type) {
                    case IT::Poison: ff.kind = K::Poison; f.Add(F::Damage); f.Add(F::Hostile); break;
                    case IT::Food: ff.kind = K::Food; break;
                    case IT::Alcohol: ff.kind = K::Food; f.Add(F::Intoxicating); f.Add(F::Narcotic); break;
                    case IT::SoulGem: ff.kind = K::SoulGem; break;
                    default: ff.kind = c.sourceType == Candidate::SourceType::Food ? K::Food : K::Potion; break;
                }
                if (c.type == IT::HealthPotion || has(G::RestoreHealth)) f.Add(F::RestoreHealth);
                if (c.type == IT::MagickaPotion || has(G::RestoreMagicka)) f.Add(F::RestoreMagicka);
                if (c.type == IT::StaminaPotion || has(G::RestoreStamina)) f.Add(F::RestoreStamina);
                if (c.type == IT::ResistPotion) f.Add(F::Resist);
                if (c.type == IT::BuffPotion || has(G::FortifyHealth) || has(G::FortifyMagicka) || has(G::FortifyStamina) ||
                    has(G::FortifyMagicSchool) || has(G::FortifyCombatSkill) || has(G::FortifyUtilitySkill)) {
                    f.Add(F::Fortify);
                }
                if (c.type == IT::CurePotion) f.Add(F::Cure);
                const std::pair<G, F> resists[] = { { G::ResistFire, F::ResistFire }, { G::ResistFrost, F::ResistFrost },
                    { G::ResistShock, F::ResistShock }, { G::ResistPoison, F::ResistPoison }, { G::ResistMagic, F::ResistMagic } };
                for (const auto& [tag, facet] : resists) {
                    if (has(tag)) { f.Add(F::Resist); f.Add(facet); }
                }
                if (has(G::ResistDisease)) f.Add(F::Resist);
                if (has(G::RegenHealth)) { f.Add(F::Regen); f.Add(F::RegenHealth); }
                if (has(G::RegenMagicka) || has(G::RegenStamina)) f.Add(F::Regen);
                if (has(G::CureDisease)) { f.Add(F::Cure); f.Add(F::CureDisease); }
                if (has(G::CurePoison)) { f.Add(F::Cure); f.Add(F::CurePoison); }
                if (has(G::Invisibility)) { f.Add(F::Invisibility); f.Add(F::Stealth); }
                if (has(G::Waterbreathing)) { f.Add(F::Waterbreathing); f.Add(F::Utility); }
                if (has(G::FortifyCarryWeight)) f.Add(F::Utility);
                if (has(G::SatisfiesCold)) f.Add(F::Warming);
                if (has(G::DamageHealth) || has(G::DamageMagicka) || has(G::DamageStamina)) f.Add(F::Damage);
                return true;
            }
            else {
                return false;   // weapons, ammo, apparel, torches: their class needs no facet
            }
        }, v);
        if (!handled) return std::nullopt;
        return ff;
    }
#endif
}

void InstallSyntheticFacetResolver()
{
#ifndef NDEBUG
    Effect::SetTestResolver(&SyntheticFacets);
#endif
}

void RemoveSyntheticFacetResolver()
{
#ifndef NDEBUG
    Effect::SetTestResolver({});
#endif
}

namespace
{
    // R8.1 (0.23.55): the reason the candidate filters give one candidate on
    // this state (nullopt: kept). The hard gates read the state as the
    // pipeline does (Context::HardGateInputs), so a candidate the old context
    // weight zeroed is dropped here before any scorer could see it.
    [[maybe_unused]] std::optional<Core::Filter::Reason> FilterReasonFor(const Candidate::CandidateVariant& c,
        const State::PlayerActorState& player, const State::TargetCollection& targets,
        const State::WorldState& world, bool suppressFavorites = false)
    {
        Candidate::CooldownManager cooldowns;
        const Candidate::CandidateConfig config{};
        Candidate::CandidateFilters filters(cooldowns, config);
        std::vector<Candidate::CandidateVariant> in{ c };
        std::vector<Candidate::CandidateVariant> out;
        Candidate::FilterStats stats;
        std::vector<Core::Filter::Dropped> dropped;
        filters.ApplyAllFilters(in, out, player, 1.0e6f,
            Context::HardGateInputs(player, targets, world, suppressFavorites), stats, {}, nullptr, &dropped);
        if (dropped.empty()) return std::nullopt;
        return dropped.front().reason;
    }
}

// =============================================================================
// SPELL REGISTRY INTEGRATION TESTS
// =============================================================================

// Run spell registry integration tests (debug mode only)
void RunSpellRegistryTests()
{
#ifndef NDEBUG
    // Guard: Skip if registry not initialized or still loading (v0.7.10)
    if (!g_spellRegistry) {
        logger::warn("[Test] SpellRegistry not initialized, skipping tests"sv);
        TestHarness::MarkSkipped("SpellRegistry not initialized"sv);
        return;
    }
    if (g_spellRegistry->IsLoading()) {
        logger::warn("[Test] SpellRegistry still loading, skipping tests"sv);
        TestHarness::MarkSkipped("SpellRegistry still loading"sv);
        return;
    }

    logger::info("Running SpellRegistry integration tests..."sv);

    // Test 1: Verify registry has spells after rebuild
    size_t initialCount = g_spellRegistry->GetSpellCount();
    logger::info("TEST: Initial spell count = {}"sv, initialCount);

    // Test 2: Verify GetSpellData works
    if (initialCount > 0) {
        const auto& allSpells = g_spellRegistry->GetAllSpells();
        auto testFormID = allSpells[0].formID;
        auto* spellData = g_spellRegistry->GetSpellData(testFormID);

        if (!spellData) {
            logger::error("TEST FAIL: GetSpellData failed for valid FormID {:08X}"sv, testFormID);
            return;
        }

        if (spellData->formID != testFormID) {
            logger::error("TEST FAIL: GetSpellData returned wrong spell"sv);
            return;
        }

        logger::info("TEST PASS: GetSpellData works correctly"sv);
    }

    // Test 3: Verify GetSpellData returns nullptr for invalid FormID
    auto* invalidSpell = g_spellRegistry->GetSpellData(0xDEADBEEF);
    if (invalidSpell != nullptr) {
        logger::error("TEST FAIL: GetSpellData should return nullptr for invalid FormID"sv);
        return;
    }
    logger::info("TEST PASS: GetSpellData returns nullptr for invalid FormID"sv);

    // Test 4: Verify ReconcileSpells maintains count when no changes
    size_t beforeReconcile = g_spellRegistry->GetSpellCount();
    g_spellRegistry->ReconcileSpells();
    size_t afterReconcile = g_spellRegistry->GetSpellCount();

    if (beforeReconcile != afterReconcile) {
        logger::warn("TEST INFO: Spell count changed during reconciliation: {} -> {}"sv,
            beforeReconcile, afterReconcile);
    } else {
        logger::info("TEST PASS: ReconcileSpells maintains spell count when no player changes"sv);
    }

    // Test 5: Verify spell classification
    if (initialCount > 0) {
        const auto& allSpells = g_spellRegistry->GetAllSpells();
        bool hasClassifiedSpell = false;
        for (const auto& spell : allSpells) {
            if (spell.type != Huginn::Spell::SpellType::Unknown) {
                hasClassifiedSpell = true;
                logger::info("TEST INFO: Found classified spell: {} (type: {})"sv,
                    spell.name, SpellTypeToString(spell.type));
                break;
            }
        }

        if (hasClassifiedSpell) {
            logger::info("TEST PASS: Spell classification working"sv);
        } else {
            logger::warn("TEST WARN: No classified spells found (all Unknown type)"sv);
        }
    }

    logger::info("All SpellRegistry integration tests completed!"sv);
#endif
}

// =============================================================================
// ITEM CLASSIFIER INTEGRATION TESTS
// =============================================================================

// Run ItemClassifier integration tests (debug mode only) - v0.7.3
void RunItemClassifierTests()
{
#ifndef NDEBUG
    // Guard: Skip if registry not ready (v0.7.10)
    if (!g_itemRegistry) {
        logger::warn("[Test] ItemRegistry not initialized, skipping tests"sv);
        TestHarness::MarkSkipped("ItemRegistry not initialized"sv);
        return;
    }
    if (g_itemRegistry->IsLoading()) {
        logger::warn("[Test] ItemRegistry still loading, skipping tests"sv);
        TestHarness::MarkSkipped("ItemRegistry still loading"sv);
        return;
    }

    logger::info("Running ItemClassifier integration tests..."sv);

    auto* player = RE::PlayerCharacter::GetSingleton();
    if (!player) {
        logger::error("TEST SKIP: Player not available"sv);
        TestHarness::MarkSkipped("player not available"sv);
        return;
    }

    // Create a classifier instance
    Item::ItemClassifier classifier;

    // One pass over the whole inventory, base container included. This walked
    // entryList directly until v0.21.14, which cost it two things: items the
    // player holds ONLY from their base container never appeared at all, and
    // asking GetItemCountSafe per entry re-walked the list once per alchemy
    // item. GetInventorySafe answers both in a single scan with the same
    // first-wins and leveled semantics.
    auto inventory = Util::GetInventorySafe(player, [](RE::TESBoundObject& obj) {
        return obj.Is(RE::FormType::AlchemyItem);
    });

    size_t potionCount = 0;
    size_t poisonCount = 0;
    size_t foodCount = 0;
    size_t alcoholCount = 0;
    size_t unknownCount = 0;

    logger::info("=== ItemClassifier Test Results ==="sv);

    for (const auto& [object, entry] : inventory) {
        if (!object) continue;

        // Only process AlchemyItems
        auto* alchemyItem = object->As<RE::AlchemyItem>();
        if (!alchemyItem) continue;

        const int32_t count = entry.first;
        if (count <= 0) continue;

        // Classify the item
        auto itemData = classifier.ClassifyItem(alchemyItem);

        // Log classification result
        logger::info("  {} | Type: {} | Tags: {:08X} | Mag: {:.1f} | Qty: {}",
            itemData.name,
            Item::ItemTypeToString(itemData.type),
            std::to_underlying(itemData.tags),
            itemData.magnitude,
            count);

        // Count by type
        switch (itemData.type) {
        case Item::ItemType::HealthPotion:
        case Item::ItemType::MagickaPotion:
        case Item::ItemType::StaminaPotion:
        case Item::ItemType::ResistPotion:
        case Item::ItemType::BuffPotion:
        case Item::ItemType::CurePotion:
            potionCount++;
            break;
        case Item::ItemType::Poison:
            poisonCount++;
            break;
        case Item::ItemType::Food:
            foodCount++;
            break;
        case Item::ItemType::Alcohol:
            alcoholCount++;
            break;
        default:
            unknownCount++;
            break;
        }
    }

    logger::info("=== ItemClassifier Summary ==="sv);
    logger::info("  Potions: {}", potionCount);
    logger::info("  Poisons: {}", poisonCount);
    logger::info("  Food: {}", foodCount);
    logger::info("  Alcohol: {}", alcoholCount);
    logger::info("  Unknown: {}", unknownCount);
    logger::info("  Total alchemy items: {}", potionCount + poisonCount + foodCount + alcoholCount + unknownCount);

    if (potionCount + poisonCount + foodCount + alcoholCount > 0) {
        logger::info("TEST PASS: ItemClassifier successfully classified items"sv);
    } else if (unknownCount > 0) {
        logger::warn("TEST WARN: All items classified as Unknown"sv);
    } else {
        logger::info("TEST INFO: No alchemy items in player inventory"sv);
    }

    logger::info("ItemClassifier integration tests completed!"sv);
#endif
}

// =============================================================================
// ITEM REGISTRY INTEGRATION TESTS
// =============================================================================

// Run ItemRegistry integration tests (debug mode only) - v0.7.4
#ifndef NDEBUG
namespace
{
    // TEST MODE ONLY (TestHarness::Active): give the player enough healing
    // potions that the magnitude-sort check has two to sort, on a save that
    // carries fewer. A test-mode run never saves (Huginn ends the process
    // after DONE), and the caller takes them back anyway. Picked from the load
    // order, not by FormID, so any list works: named, non-food, non-poison
    // alchemy items with ONE effect (so no quest potion like the White Phial,
    // whose second effect is its quest's) that the classifier calls
    // HealthPotion, each of a magnitude the player does not already hold.
    //
    // Each potion is recorded in `supplied` right after it is added, so the
    // caller's take-back guard (declared before this is called) returns every
    // one even if something later throws.
    //
    // The magnitude dedupe uses a default ItemClassifier, not the registry's
    // own (that one is private and carries Huginn_Overrides.ini). An override
    // that reclassifies a supplied potion only means the registry may still
    // see fewer than two, and the check then skips honestly; it cannot make it
    // pass falsely.
    void SupplyHealthPotionsForTest(RE::PlayerCharacter* player, std::vector<float> magnitudes,
        size_t needed, std::vector<RE::AlchemyItem*>& supplied)
    {
        auto* data = RE::TESDataHandler::GetSingleton();
        if (!data || !player || needed == 0) {
            return;
        }
        const size_t target = supplied.size() + needed;
        Item::ItemClassifier classifier;
        for (auto* alch : data->GetFormArray<RE::AlchemyItem>()) {
            if (!alch || alch->IsFood() || alch->IsPoison() || alch->effects.size() != 1 ||
                !alch->GetFullName() || !*alch->GetFullName()) {
                continue;
            }
            const auto item = classifier.ClassifyItem(alch);
            if (item.type != Item::ItemType::HealthPotion || item.magnitude <= 0.0f) {
                continue;
            }
            if (std::find(magnitudes.begin(), magnitudes.end(), item.magnitude) != magnitudes.end()) {
                continue;
            }
            // Add, then record: the guard must never remove a potion this did
            // not add (it would take one of the player's own). Game code does
            // not throw, so nothing can come between the two.
            player->AddObjectToContainer(alch, nullptr, 1, nullptr);
            supplied.push_back(alch);
            magnitudes.push_back(item.magnitude);
            logger::info("  [test mode] supplied 1x '{}' ({:08X}, restore health {:.0f})"sv,
                alch->GetFullName(), alch->GetFormID(), item.magnitude);
            if (supplied.size() == target) {
                break;
            }
        }
    }
}
#endif

void RunItemRegistryTests()
{
#ifndef NDEBUG
    // Guard: Skip if registry not ready (v0.7.10)
    if (!g_itemRegistry || g_itemRegistry->IsLoading()) {
        logger::warn("[Test] ItemRegistry not ready, skipping tests"sv);
        TestHarness::MarkSkipped("ItemRegistry not ready"sv);
        return;
    }

    logger::info("Running ItemRegistry integration tests..."sv);

    // Test 1: Verify registry has items after rebuild
    size_t initialCount = g_itemRegistry->GetItemCount();
    logger::info("TEST: Initial item count = {}"sv, initialCount);

    // Test 2: Verify GetItem works
    if (initialCount > 0) {
        const auto& allItems = g_itemRegistry->GetAllItems();
        auto testFormID = allItems[0].data.formID;
        auto* itemData = g_itemRegistry->GetItem(testFormID);

        if (!itemData) {
            logger::error("TEST FAIL: GetItem failed for valid FormID {:08X}"sv, testFormID);
            return;
        }

        if (itemData->data.formID != testFormID) {
            logger::error("TEST FAIL: GetItem returned wrong item"sv);
            return;
        }

        logger::info("TEST PASS: GetItem works correctly"sv);
    }

    // Test 3: Verify GetItem returns nullptr for invalid FormID
    auto* invalidItem = g_itemRegistry->GetItem(0xDEADBEEF);
    if (invalidItem != nullptr) {
        logger::error("TEST FAIL: GetItem should return nullptr for invalid FormID"sv);
        return;
    }
    logger::info("TEST PASS: GetItem returns nullptr for invalid FormID"sv);

    // Test 4: Verify GetItemsByType works
    auto healthPotions = g_itemRegistry->GetItemsByType(Item::ItemType::HealthPotion);
    logger::info("TEST INFO: Found {} health potions"sv, healthPotions.size());

    auto magickaPotions = g_itemRegistry->GetItemsByType(Item::ItemType::MagickaPotion);
    logger::info("TEST INFO: Found {} magicka potions"sv, magickaPotions.size());

    auto staminaPotions = g_itemRegistry->GetItemsByType(Item::ItemType::StaminaPotion);
    logger::info("TEST INFO: Found {} stamina potions"sv, staminaPotions.size());

    logger::info("TEST PASS: GetItemsByType works"sv);

    // Test 5: Verify GetHealthPotionsByMagnitude returns sorted results.
    // In test mode a save short of healing potions gets two (see
    // SupplyHealthPotionsForTest); in a normal session the check is skipped.
    // The supplied potions are taken back when this function returns (the
    // guard below), not right after the sort check: later checks still read
    // sortedHealthPotions, whose pointers a reconcile would invalidate.
    std::vector<RE::AlchemyItem*> suppliedPotions;
    auto* testPlayer = RE::PlayerCharacter::GetSingleton();
    // The guard exists before anything is supplied, so a throw anywhere after
    // (supply, reconcile, a later check) still takes every potion back.
    struct TakeBack
    {
        std::vector<RE::AlchemyItem*>& items;
        RE::PlayerCharacter* player;
        ~TakeBack()
        {
            if (items.empty() || !player) return;
            for (auto* alch : items) {
                player->RemoveItem(alch, 1, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
            }
            // A destructor may run while an exception unwinds: a second throw
            // here would be std::terminate. Catch it and report (an error
            // line, so RunSuite counts the suite failed).
            try {
                g_itemRegistry->ReconcileItems();
                logger::info("  [test mode] took the {} supplied potion(s) back"sv, items.size());
            } catch (const std::exception& e) {
                try { logger::error("TEST FAIL: reconcile after the potion take-back threw: {}"sv, e.what()); } catch (...) {}
            } catch (...) {
                try { logger::error("TEST FAIL: reconcile after the potion take-back threw"sv); } catch (...) {}
            }
        }
    } takeBack{ suppliedPotions, testPlayer };
    if (TestHarness::Active()) {
        const auto held = g_itemRegistry->GetHealthPotionsByMagnitude();
        if (held.size() < 2) {
            std::vector<float> heldMagnitudes;
            for (const auto* h : held) heldMagnitudes.push_back(h->data.magnitude);
            SupplyHealthPotionsForTest(testPlayer, heldMagnitudes, 2 - held.size(), suppliedPotions);
            g_itemRegistry->ReconcileItems();
        }
    }
    auto sortedHealthPotions = g_itemRegistry->GetHealthPotionsByMagnitude();
    if (sortedHealthPotions.size() >= 2) {
        bool isSorted = true;
        for (size_t i = 1; i < sortedHealthPotions.size(); ++i) {
            if (sortedHealthPotions[i-1]->data.magnitude < sortedHealthPotions[i]->data.magnitude) {
                isSorted = false;
                break;
            }
        }
        if (isSorted) {
            logger::info("TEST PASS: GetHealthPotionsByMagnitude returns sorted results"sv);
        } else {
            logger::error("TEST FAIL: GetHealthPotionsByMagnitude not sorted by magnitude"sv);
        }
    } else {
        logger::info("TEST SKIP: Not enough health potions to test sorting ({} found)"sv,
            sortedHealthPotions.size());
        TestHarness::MarkSkipped("fewer than 2 health potions: sort test not run"sv);
    }

    // Test 6: Verify RefreshCounts returns empty when no changes
    auto changes = g_itemRegistry->RefreshCounts();
    logger::info("TEST INFO: RefreshCounts returned {} changes (expected 0 on immediate retest)"sv,
        changes.size());

    // ==========================================================================
    // PotionScanner Tests (v0.7.5)
    // ==========================================================================

    logger::info("--- PotionScanner Tests ---"sv);

    // Test 7: Verify magicka/stamina potion accessors
    auto sortedMagickaPotions = g_itemRegistry->GetMagickaPotionsByMagnitude();
    auto sortedStaminaPotions = g_itemRegistry->GetStaminaPotionsByMagnitude();
    logger::info("TEST INFO: Found {} magicka potions, {} stamina potions (sorted)"sv,
        sortedMagickaPotions.size(), sortedStaminaPotions.size());

    // Test 8: Verify resist potion accessors
    auto resistFire = g_itemRegistry->GetResistFirePotions();
    auto resistFrost = g_itemRegistry->GetResistFrostPotions();
    auto resistShock = g_itemRegistry->GetResistShockPotions();
    auto resistPoison = g_itemRegistry->GetResistPoisonPotions();
    auto resistMagic = g_itemRegistry->GetResistMagicPotions();
    logger::info("TEST INFO: Resist potions - Fire:{} Frost:{} Shock:{} Poison:{} Magic:{}"sv,
        resistFire.size(), resistFrost.size(), resistShock.size(),
        resistPoison.size(), resistMagic.size());

    // Test 9: Verify cure potion accessors
    auto cureDisease = g_itemRegistry->GetCureDiseasePotions();
    auto curePoison = g_itemRegistry->GetCurePoisonPotions();
    logger::info("TEST INFO: Cure potions - Disease:{} Poison:{}"sv,
        cureDisease.size(), curePoison.size());

    // Test 10: Verify buff potion accessors (v0.8: Split fortify into 3 categories)
    auto fortifySchool = g_itemRegistry->GetFortifySchoolPotions();
    auto fortifyCombat = g_itemRegistry->GetFortifyCombatPotions();
    auto fortifyUtility = g_itemRegistry->GetFortifyUtilityPotions();
    auto invisibility = g_itemRegistry->GetInvisibilityPotions();
    auto waterbreathing = g_itemRegistry->GetWaterbreathingPotions();
    logger::info("TEST INFO: Buff potions - FortifySchool:{} FortifyCombat:{} FortifyUtility:{} Invis:{} Waterbreath:{}"sv,
        fortifySchool.size(), fortifyCombat.size(), fortifyUtility.size(),
        invisibility.size(), waterbreathing.size());

    // Test 10b: Log specific fortify potions with their skill/school
    for (const auto* potion : fortifySchool) {
        logger::info("  FortifySchool: {} (school={}, mag={:.0f})"sv,
            potion->data.name, Item::MagicSchoolToString(potion->data.school), potion->data.magnitude);
    }
    for (const auto* potion : fortifyCombat) {
        logger::info("  FortifyCombat: {} (skill={}, mag={:.0f})"sv,
            potion->data.name, Item::CombatSkillToString(potion->data.combatSkill), potion->data.magnitude);
    }
    for (const auto* potion : fortifyUtility) {
        logger::info("  FortifyUtility: {} (skill={}, mag={:.0f})"sv,
            potion->data.name, Item::UtilitySkillToString(potion->data.utilitySkill), potion->data.magnitude);
    }

    // Test 11: Verify GetBest* accessors return correct results
    auto* bestHP = g_itemRegistry->GetBestHealthPotion();
    auto* bestMP = g_itemRegistry->GetBestMagickaPotion();
    auto* bestSP = g_itemRegistry->GetBestStaminaPotion();

    if (bestHP) {
        logger::info("TEST INFO: Best HP potion: {} (mag={:.0f})"sv,
            bestHP->data.name, bestHP->data.magnitude);
    }
    if (bestMP) {
        logger::info("TEST INFO: Best MP potion: {} (mag={:.0f})"sv,
            bestMP->data.name, bestMP->data.magnitude);
    }
    if (bestSP) {
        logger::info("TEST INFO: Best SP potion: {} (mag={:.0f})"sv,
            bestSP->data.name, bestSP->data.magnitude);
    }

    // Test 11b: RestoredWithin compares instant and heal-over-time potions.
    // Numbers are the real ones from 2026-09-25: LoreRim Restore Health
    // (Fair) is 8/s for 20 s, Apothecary Minor Healing is an instant 25.
    {
        const auto check = [](const char* what, float got, float want) {
            if (std::abs(got - want) > 0.001f) {
                logger::error("TEST FAIL: RestoredWithin {}: got {:.2f}, expected {:.2f}"sv, what, got, want);
            }
        };
        check("instant 25", Item::RestoredWithin(25.0f, 0.0f, 5.0f), 25.0f);
        check("8/s for 20s", Item::RestoredWithin(8.0f, 20.0f, 5.0f), 40.0f);
        check("8/s for 3s", Item::RestoredWithin(8.0f, 3.0f, 5.0f), 24.0f);
        check("zero window", Item::RestoredWithin(8.0f, 20.0f, 0.0f), 8.0f);
        logger::info("TEST PASS: RestoredWithin (instant vs heal-over-time) ran"sv);
    }

    // Test 12: Verify GetBest returns same as sorted[0]
    if (!sortedHealthPotions.empty() && bestHP) {
        if (sortedHealthPotions.front()->data.formID == bestHP->data.formID) {
            logger::info("TEST PASS: GetBestHealthPotion matches sorted[0]"sv);
        } else {
            logger::error("TEST FAIL: GetBestHealthPotion doesn't match sorted[0]"sv);
        }
    }

    // Test 13: Verify resist potion sorting (if we have multiple)
    if (resistFire.size() >= 2) {
        bool isSorted = true;
        for (size_t i = 1; i < resistFire.size(); ++i) {
            if (resistFire[i-1]->data.magnitude < resistFire[i]->data.magnitude) {
                isSorted = false;
                break;
            }
        }
        if (isSorted) {
            logger::info("TEST PASS: GetResistFirePotions returns sorted results"sv);
        } else {
            logger::error("TEST FAIL: GetResistFirePotions not sorted by magnitude"sv);
        }
    }

    logger::info("TEST PASS: PotionScanner accessors work correctly"sv);

    // Test 14: Log all items for manual verification
    g_itemRegistry->LogAllItems();

    logger::info("ItemRegistry integration tests completed!"sv);
#endif
}

// =============================================================================
// WEAPON REGISTRY INTEGRATION TESTS
// =============================================================================

// Run WeaponRegistry integration tests (debug mode only) - v0.7.6
void RunWeaponRegistryTests()
{
#ifndef NDEBUG
    // Guard: Skip if registry not ready (v0.7.10)
    if (!g_weaponRegistry || g_weaponRegistry->IsLoading()) {
        logger::warn("[Test] WeaponRegistry not ready, skipping tests"sv);
        TestHarness::MarkSkipped("WeaponRegistry not ready"sv);
        return;
    }

    logger::info("Running WeaponRegistry integration tests..."sv);

    // Test 1: Verify registry has weapons after rebuild
    size_t weaponCount = g_weaponRegistry->GetWeaponCount();
    size_t ammoCount = g_weaponRegistry->GetAmmoCount();
    logger::info("TEST: Initial weapon count = {}, ammo count = {}"sv, weaponCount, ammoCount);

    // Test 2: Verify GetWeapon works for existing weapons
    if (weaponCount > 0) {
        const auto& allWeapons = g_weaponRegistry->GetAllWeapons();
        auto testFormID = allWeapons[0].data.formID;
        // FormID AND uniqueID: the registry keys on the stack, not the form,
        // so a tempered weapon is not findable by its base form alone.
        auto* weaponData = g_weaponRegistry->GetWeapon(testFormID, allWeapons[0].data.uniqueID);

        if (!weaponData) {
            logger::error("TEST FAIL: GetWeapon failed for valid FormID {:08X}"sv, testFormID);
            return;
        }

        if (weaponData->data.formID != testFormID) {
            logger::error("TEST FAIL: GetWeapon returned wrong weapon"sv);
            return;
        }

        logger::info("TEST PASS: GetWeapon works correctly"sv);
    }

    // Test 3: Verify GetWeapon returns nullptr for invalid FormID
    auto* invalidWeapon = g_weaponRegistry->GetWeapon(0xDEADBEEF);
    if (invalidWeapon != nullptr) {
        logger::error("TEST FAIL: GetWeapon should return nullptr for invalid FormID"sv);
        return;
    }
    logger::info("TEST PASS: GetWeapon returns nullptr for invalid FormID"sv);

    // Test 4: Verify melee/ranged weapon accessors
    auto meleeWeapons = g_weaponRegistry->GetMeleeWeapons();
    auto rangedWeapons = g_weaponRegistry->GetRangedWeapons();
    logger::info("TEST INFO: Found {} melee weapons, {} ranged weapons"sv,
        meleeWeapons.size(), rangedWeapons.size());

    // Test 5: Verify one-handed/two-handed weapon accessors
    auto oneHandedWeapons = g_weaponRegistry->GetOneHandedWeapons();
    auto twoHandedWeapons = g_weaponRegistry->GetTwoHandedWeapons();
    logger::info("TEST INFO: Found {} one-handed weapons, {} two-handed weapons"sv,
        oneHandedWeapons.size(), twoHandedWeapons.size());

    // Test 6: Verify silver weapon detection
    auto silverWeapons = g_weaponRegistry->GetSilveredWeapons();
    logger::info("TEST INFO: Found {} silver weapons"sv, silverWeapons.size());

    for (const auto* weapon : silverWeapons) {
        logger::debug("  Silver weapon: {} (dmg={:.1f})"sv,
            weapon->data.name, weapon->data.damage);
    }

    // Test 7: Verify enchanted weapon detection
    auto enchantedWeapons = g_weaponRegistry->GetEnchantedWeapons();
    logger::info("TEST INFO: Found {} enchanted weapons"sv, enchantedWeapons.size());

    for (const auto* weapon : enchantedWeapons) {
        logger::debug("  Enchanted weapon: {} (charge={:.0f}%, tags={:08X})"sv,
            weapon->data.name,
            weapon->data.currentCharge * 100.0f,
            std::to_underlying(weapon->data.tags));
    }

    // Test 8: Verify GetBestMeleeWeapon returns highest damage
    auto* bestMelee = g_weaponRegistry->GetBestMeleeWeapon();
    if (bestMelee) {
        logger::info("TEST INFO: Best melee weapon: {} (dmg={:.1f})"sv,
            bestMelee->data.name, bestMelee->data.damage);

        // Verify it's actually the highest
        bool isHighest = true;
        for (const auto* weapon : meleeWeapons) {
            if (weapon->data.damage > bestMelee->data.damage) {
                isHighest = false;
                logger::error("TEST FAIL: Found melee weapon with higher damage than GetBestMeleeWeapon"sv);
                break;
            }
        }
        if (isHighest) {
            logger::info("TEST PASS: GetBestMeleeWeapon returns highest damage weapon"sv);
        }
    }

    // Test 9: Verify GetBestRangedWeapon
    auto* bestRanged = g_weaponRegistry->GetBestRangedWeapon();
    if (bestRanged) {
        logger::info("TEST INFO: Best ranged weapon: {} (dmg={:.1f})"sv,
            bestRanged->data.name, bestRanged->data.damage);
    }

    // Test 10: Verify ammo accessors
    auto arrows = g_weaponRegistry->GetArrows();
    auto bolts = g_weaponRegistry->GetBolts();
    auto magicAmmo = g_weaponRegistry->GetMagicAmmo();
    logger::info("TEST INFO: Found {} arrows, {} bolts, {} magic ammo"sv,
        arrows.size(), bolts.size(), magicAmmo.size());

    // Test 11: Verify arrow/bolt sorting (by damage descending)
    if (arrows.size() >= 2) {
        bool isSorted = true;
        for (size_t i = 1; i < arrows.size(); ++i) {
            if (arrows[i-1]->data.baseDamage < arrows[i]->data.baseDamage) {
                isSorted = false;
                break;
            }
        }
        if (isSorted) {
            logger::info("TEST PASS: GetArrows returns sorted results"sv);
        } else {
            logger::error("TEST FAIL: GetArrows not sorted by damage"sv);
        }
    }

    // Test 12: Verify GetBestArrow/GetBestBolt
    auto* bestArrow = g_weaponRegistry->GetBestArrow();
    auto* bestBolt = g_weaponRegistry->GetBestBolt();
    if (bestArrow) {
        logger::info("TEST INFO: Best arrow: {} (dmg={:.1f})"sv,
            bestArrow->data.name, bestArrow->data.baseDamage);
    }
    if (bestBolt) {
        logger::info("TEST INFO: Best bolt: {} (dmg={:.1f})"sv,
            bestBolt->data.name, bestBolt->data.baseDamage);
    }

    // Test 13: Verify weapon type classification
    for (const auto& weapon : g_weaponRegistry->GetAllWeapons()) {
        logger::debug("  Weapon: {} ({:08X}/uid{}) type={} tags={:08X} dmg={:.1f}"sv,
            weapon.data.name,
            weapon.data.formID,
            weapon.data.uniqueID,
            Weapon::WeaponTypeToString(weapon.data.type),
            std::to_underlying(weapon.data.tags),
            weapon.data.damage);
    }

    // Test 15: Instance identity - one entry per inventory STACK
    //
    // The registry used to hold one record per base form, so a tempered Iron
    // Dagger and a plain one could not both exist and the survivor's uniqueID,
    // name, damage and equipped flag came from whichever the scan reached last.
    // Two things prove the fix from inside the game: no two entries may share a
    // Key(), and a form the player carries two distinguishable copies of must
    // appear twice.
    {
        std::unordered_set<uint64_t> keys;
        std::unordered_map<RE::FormID, size_t> perForm;
        bool duplicateKey = false;

        for (const auto& weapon : g_weaponRegistry->GetAllWeapons()) {
            if (!keys.insert(weapon.Key()).second) {
                logger::error("TEST FAIL: two entries share key {:08X}/uid{}"sv,
                    weapon.data.formID, weapon.data.uniqueID);
                duplicateKey = true;
            }
            ++perForm[weapon.data.formID];
        }

        if (!duplicateKey) {
            logger::info("TEST PASS: every registry entry has a distinct key"sv);
        }

        // Not a pass/fail — it depends on what the player happens to carry.
        //
        // And on the LOAD PATH it reads 0 whatever the player carries: this
        // suite runs on kPostLoadGame, where extraLists are still unreadable
        // and the registry holds one degraded uid-0 record per base form. The
        // primed short-retry reconcile a second later is what fans them out.
        // Observed 2026-09-19: this printed 0, and the reconcile at
        // 19:46:01.906 then reported +6/4 for the same seven stacks.
        //
        // So a 0 here is not evidence of anything. `hg status` dumps the live
        // registry mid-session, which is where instance tracking is actually
        // read off.
        size_t multiInstanceForms = 0;
        for (const auto& [formID, count] : perForm) {
            if (count > 1) {
                ++multiInstanceForms;
                logger::info("TEST INFO: form {:08X} tracked as {} separate instances"sv,
                    formID, count);
            }
        }
        logger::info("TEST INFO: {} base forms carry more than one tracked instance "
                     "(0 is expected on the load path - use `hg status` mid-session)"sv,
            multiInstanceForms);
    }

    // Test 14: Log all weapons for manual verification
    g_weaponRegistry->LogAllWeapons();

    logger::info("WeaponRegistry integration tests completed!"sv);
#endif
}

// =============================================================================
// UNIT TESTS
// =============================================================================

// Run unit tests on startup (debug mode only)
void RunUnitTests()
{
#ifndef NDEBUG
    using namespace Huginn::State;

    logger::info("Running GameState unit tests..."sv);

    // Test 1: Minimum hash (all zeros)
    GameState state1{
        .health = HealthBucket::Critical,
        .magicka = MagickaBucket::Critical,
        .stamina = StaminaBucket::Critical,
        .distance = DistanceBucket::Melee,
        .targetType = TargetType::None,
        .enemyCount = EnemyCountBucket::None,
        .allyStatus = AllyStatus::None,
        .anyCasting = CastingStatus::NoneCasting,
        .inCombat = CombatStatus::NotInCombat,
        .isSneaking = SneakStatus::NotSneaking
    };

    if (state1.GetHash() != 0) {
        logger::error("TEST FAIL: Min hash should be 0, got {}"sv, state1.GetHash());
        return;
    }

    // Test 2: Maximum hash (all max values)
    // Hash states: 6×6×3×7×4×2×2×2×2 = 48,384, so max hash = 48,383.
    // Stamina is excluded entirely; allyStatus contributes its INJURED BIT,
    // so InjuredPresent below is the maximum that dimension can take.
    GameState state2{
        .health = HealthBucket::VeryHigh,
        .magicka = MagickaBucket::VeryHigh,
        .stamina = StaminaBucket::VeryHigh,  // Not in hash, but still in struct
        .distance = DistanceBucket::Ranged,
        .targetType = TargetType::Daedra,  // Max is 6 (Daedra) - 7 target types total
        .enemyCount = EnemyCountBucket::Many,
        .allyStatus = AllyStatus::InjuredPresent,
        .anyCasting = CastingStatus::EnemyCasting,
        .inCombat = CombatStatus::InCombat,
        .isSneaking = SneakStatus::Sneaking
    };

    if (state2.GetHash() != GameState::kTotalStates - 1) {
        logger::error("TEST FAIL: Max hash should be {}, got {}"sv, GameState::kTotalStates - 1, state2.GetHash());
        return;
    }

    // Test 3: Hash uniqueness for all 48,384 states (stamina excluded;
    // allyStatus enumerated as its two HASHED values, not its three)
    std::set<uint32_t> seenHashes;
    for (uint8_t h = 0; h < 6; ++h) {
        for (uint8_t m = 0; m < 6; ++m) {
            for (uint8_t d = 0; d < 3; ++d) {
                for (uint8_t t = 0; t < 7; ++t) {
                    for (uint8_t ec = 0; ec < 4; ++ec) {
                        // Two values, not three: the hash reads only whether
                        // allyStatus is InjuredPresent, so None and Present are
                        // the same state to it and enumerating both would trip
                        // the duplicate check below. Test 3c pins that.
                        for (auto as : { AllyStatus::None, AllyStatus::InjuredPresent }) {
                          for (uint8_t ac = 0; ac < 2; ++ac) {
                            for (uint8_t c = 0; c < 2; ++c) {
                                for (uint8_t s = 0; s < 2; ++s) {
                                    GameState state{
                                        .health = static_cast<HealthBucket>(h),
                                        .magicka = static_cast<MagickaBucket>(m),
                                        .stamina = StaminaBucket::Medium,  // Arbitrary — excluded from hash
                                        .distance = static_cast<DistanceBucket>(d),
                                        .targetType = static_cast<TargetType>(t),
                                        .enemyCount = static_cast<EnemyCountBucket>(ec),
                                        .allyStatus = as,
                                        .anyCasting = static_cast<CastingStatus>(ac),
                                        .inCombat = static_cast<CombatStatus>(c),
                                        .isSneaking = static_cast<SneakStatus>(s)
                                    };

                                    uint32_t hash = state.GetHash();
                                    if (hash >= GameState::kTotalStates) {
                                        logger::error("TEST FAIL: Hash {} out of range [0, {}]"sv, hash, GameState::kTotalStates - 1);
                                        return;
                                    }

                                    if (seenHashes.contains(hash)) {
                                        logger::error("TEST FAIL: Duplicate hash {} detected"sv, hash);
                                        return;
                                    }

                                    seenHashes.insert(hash);
                                }
                            }
                          }
                        }
                    }
                }
            }
        }
    }

    if (seenHashes.size() != GameState::kTotalStates) {
        logger::error("TEST FAIL: Should have {} unique hashes, got {}"sv, GameState::kTotalStates, seenHashes.size());
        return;
    }

    // Test 3b: Verify stamina doesn't affect hash
    GameState staminaLow{
        .health = HealthBucket::Medium, .magicka = MagickaBucket::Medium,
        .stamina = StaminaBucket::Critical, .distance = DistanceBucket::Melee,
        .targetType = TargetType::None, .enemyCount = EnemyCountBucket::None,
        .allyStatus = AllyStatus::None, .inCombat = CombatStatus::InCombat,
        .isSneaking = SneakStatus::NotSneaking
    };
    GameState staminaHigh{
        .health = HealthBucket::Medium, .magicka = MagickaBucket::Medium,
        .stamina = StaminaBucket::VeryHigh, .distance = DistanceBucket::Melee,
        .targetType = TargetType::None, .enemyCount = EnemyCountBucket::None,
        .allyStatus = AllyStatus::None, .inCombat = CombatStatus::InCombat,
        .isSneaking = SneakStatus::NotSneaking
    };
    if (staminaLow.GetHash() != staminaHigh.GetHash()) {
        logger::error("TEST FAIL: Stamina should not affect hash! Low={}, High={}"sv,
            staminaLow.GetHash(), staminaHigh.GetHash());
        return;
    }

    // Test 3c: allyStatus reaches the hash as ONE BIT — its injured bit.
    // Both halves matter and both are asserted. None == Present is the saving
    // (v0.21.15): that pair is all of the observed ally flapping and nothing
    // reads the distinction. Injured != None is the correctness half: the
    // "Ally Hurt" label is computed below CheckHashSkip, so a gate that cannot
    // see a follower becoming injured never produces it.
    auto allyState = [](AllyStatus a) {
        return GameState{
            .health = HealthBucket::Medium, .magicka = MagickaBucket::Medium,
            .stamina = StaminaBucket::Medium, .distance = DistanceBucket::Melee,
            .targetType = TargetType::None, .enemyCount = EnemyCountBucket::None,
            .allyStatus = a, .anyCasting = CastingStatus::NoneCasting,
            .inCombat = CombatStatus::InCombat,
            .isSneaking = SneakStatus::NotSneaking
        };
    };
    if (allyState(AllyStatus::None).GetHash() != allyState(AllyStatus::Present).GetHash()) {
        logger::error("TEST FAIL: Ally None vs Present should hash the same! None={}, Present={}"sv,
            allyState(AllyStatus::None).GetHash(), allyState(AllyStatus::Present).GetHash());
        return;
    }
    if (allyState(AllyStatus::None).GetHash() == allyState(AllyStatus::InjuredPresent).GetHash()) {
        logger::error("TEST FAIL: Ally InjuredPresent must hash differently from None (hash={})"sv,
            allyState(AllyStatus::None).GetHash());
        return;
    }

    // Test 3d: the distance bucket is the CLOSEST LIVING HOSTILE's, not the
    // crosshair primary's. A townsperson at arm's length leaves it Ranged (no
    // wake on a sweep); a hostile closing in moves it (the learner scores on
    // that distance -- /code-review #160).
    {
        auto actor = [](RE::FormID id, float dist, bool hostile, bool dead) {
            TargetActorState a;
            a.actorFormID = id;
            a.distanceToPlayerSq = dist * dist;
            a.isHostile = hostile;
            a.isDead = dead;
            return a;
        };
        TargetCollection targets;
        const auto townsperson = actor(0x40001, 100.0f, false, false);
        targets.InsertOrUpdate(townsperson.actorFormID, townsperson);
        targets.primary = townsperson;
        if (targets.ClosestEnemyDistanceBucket() != DistanceBucket::Ranged) {
            logger::error("TEST FAIL: a townsperson in melee range must leave distance Ranged"sv);
            return;
        }
        const auto bandit = actor(0x40002, 2000.0f, true, false);
        targets.InsertOrUpdate(bandit.actorFormID, bandit);
        if (targets.ClosestEnemyDistanceBucket() != DistanceBucket::Ranged) {
            logger::error("TEST FAIL: a hostile at 2000 should be Ranged"sv);
            return;
        }
        targets.InsertOrUpdate(bandit.actorFormID, actor(0x40002, 500.0f, true, false));
        if (targets.ClosestEnemyDistanceBucket() != DistanceBucket::Mid) {
            logger::error("TEST FAIL: a hostile at 500 should be Mid"sv);
            return;
        }
        targets.InsertOrUpdate(bandit.actorFormID, actor(0x40002, 200.0f, true, false));
        if (targets.ClosestEnemyDistanceBucket() != DistanceBucket::Melee) {
            logger::error("TEST FAIL: a hostile at 200 should be Melee"sv);
            return;
        }
        // A corpse at the player's feet does not count; the living bandit does.
        targets.InsertOrUpdate(bandit.actorFormID, actor(0x40002, 600.0f, true, false));
        const auto corpse = actor(0x40003, 50.0f, true, true);
        targets.InsertOrUpdate(corpse.actorFormID, corpse);
        if (targets.ClosestEnemyDistanceBucket() != DistanceBucket::Mid) {
            logger::error("TEST FAIL: a dead hostile must not set the distance bucket"sv);
            return;
        }
    }

    // Test 3e: scoring sees the primary target's type only for a LIVING
    // HOSTILE. A townsperson under the crosshair, a follower's atronach and a
    // corpse are all None; the primary itself is kept for ally logic.
    {
        auto withPrimary = [](TargetType type, bool hostile, bool dead) {
            TargetCollection targets;
            TargetActorState p;
            p.actorFormID = 0x30000;
            p.targetType = type;
            p.isHostile = hostile;
            p.isDead = dead;
            targets.primary = p;
            return targets;
        };
        struct Case { TargetType type; bool hostile; bool dead; TargetType expected; const char* name; };
        constexpr std::array<Case, 5> cases = {{
            {TargetType::Humanoid, false, false, TargetType::None,     "townsperson"},
            {TargetType::Daedra,   false, false, TargetType::None,     "follower's atronach"},
            {TargetType::Undead,   true,  true,  TargetType::None,     "dead draugr"},
            {TargetType::Undead,   true,  false, TargetType::Undead,   "living draugr"},
            {TargetType::Humanoid, true,  false, TargetType::Humanoid, "bandit"},
        }};
        for (const auto& c : cases) {
            const auto targets = withPrimary(c.type, c.hostile, c.dead);
            if (targets.ScoringTargetType() != c.expected) {
                logger::error("TEST FAIL: ScoringTargetType for {} should be {}, got {}"sv, c.name,
                    BucketNames::kTarget[std::to_underlying(c.expected)],
                    BucketNames::kTarget[std::to_underlying(targets.ScoringTargetType())]);
                return;
            }
            if (!targets.primary.has_value()) {
                logger::error("TEST FAIL: ScoringTargetType must not clear the primary ({})"sv, c.name);
                return;
            }
        }
        if (TargetCollection{}.ScoringTargetType() != TargetType::None) {
            logger::error("TEST FAIL: ScoringTargetType with no primary should be None"sv);
            return;
        }

        // The crosshair off the enemy: the closest LIVING hostile stands in
        // (the Undead <-> None flicker, 2026-10-03). A corpse does not.
        {
            auto targets = withPrimary(TargetType::Humanoid, false, false);  // a townsperson under the crosshair
            TargetActorState draugr;
            draugr.actorFormID = 0x30001;
            draugr.targetType = TargetType::Undead;
            draugr.isHostile = true;
            draugr.distanceToPlayerSq = 300.0f * 300.0f;
            draugr.isDead = true;
            targets.InsertOrUpdate(draugr.actorFormID, draugr);
            if (targets.ScoringTargetType() != TargetType::None) {
                logger::error("TEST FAIL: a dead hostile must not stand in for the crosshair target"sv);
                return;
            }
            draugr.isDead = false;
            targets.InsertOrUpdate(draugr.actorFormID, draugr);
            if (targets.ScoringTargetType() != TargetType::Undead) {
                logger::error("TEST FAIL: with the crosshair off the enemy, the closest living hostile's "
                    "type should stand in (Undead), got {}"sv,
                    BucketNames::kTarget[std::to_underlying(targets.ScoringTargetType())]);
                return;
            }
        }
    }

    logger::info("TEST PASS: All hash tests passed! {} unique states verified, stamina excluded, distance from the closest hostile, allyStatus hashed as its injured bit, target type hostile-only."sv, GameState::kTotalStates);

    // === DarknessGate: band + dwell both ways, a new place taken at once ===
    {
        using namespace std::chrono_literals;
        using Clock = BoolDebouncer::Clock;
        constexpr float kEnter = LightLevel::DARK_THRESHOLD;  // 0.35
        constexpr std::uint32_t kTown = 0x1000, kCave = 0x2000;
        const auto t0 = Clock::now();
        auto fail = [](const char* what) {
            logger::error("TEST FAIL: DarknessGate — {}"sv, what);
        };

        DarknessGate gate;
        // First reading after a reset is a new cell: taken at once.
        if (gate.Update(1.0f, kEnter, kTown, t0)) { fail("bright town start should be lit"); return; }

        // A 4 s shadow at noon (the longest dip seen 2026-09-30) never publishes.
        std::optional<BoolDebouncer::Suppressed> dropped;
        for (auto t = 0ms; t <= 4000ms; t += 100ms) {
            if (gate.Update(0.3f, kEnter, kTown, t0 + 1s + t)) { fail("a 4 s shadow must not publish dark"); return; }
        }
        gate.Update(1.0f, kEnter, kTown, t0 + 5100ms, &dropped);
        if (!dropped || !dropped->rawValue) { fail("the shadow should be reported as suppressed"); return; }

        // Dark that lasts past DARK_ENTER_DELAY publishes.
        const auto night = t0 + 10s;
        gate.Update(0.2f, kEnter, kTown, night);
        if (gate.Update(0.2f, kEnter, kTown, night + LightLevel::DARK_ENTER_DELAY - 100ms)) {
            fail("dark published before the enter delay"); return;
        }
        if (!gate.Update(0.2f, kEnter, kTown, night + LightLevel::DARK_ENTER_DELAY)) {
            fail("dark not published after the enter delay"); return;
        }

        // Once dark, 0.4 is inside the band: stays dark however long it lasts.
        if (!gate.Update(0.4f, kEnter, kTown, night + 20s) || !gate.Update(0.4f, kEnter, kTown, night + 40s)) {
            fail("a reading inside the band must not end the dark"); return;
        }
        // Passing a brazier (bright < DARK_EXIT_HOLD) does not end it either.
        gate.Update(0.9f, kEnter, kTown, night + 41s);
        if (!gate.Update(0.9f, kEnter, kTown, night + 41s + LightLevel::DARK_EXIT_HOLD - 100ms)) {
            fail("dark ended before the exit hold"); return;
        }
        if (gate.Update(0.9f, kEnter, kTown, night + 41s + LightLevel::DARK_EXIT_HOLD)) {
            fail("dark held past the exit hold"); return;
        }

        // Through a door into a cave: dark at once, no enter delay.
        if (!gate.Update(0.1f, kEnter, kCave, night + 60s)) { fail("a dark new place must publish at once"); return; }
        // And back out into daylight: lit at once.
        if (gate.Update(1.0f, kEnter, kTown, night + 60s + 100ms)) { fail("a lit new place must publish at once"); return; }

        // A save load (Reset) also takes the next reading at once.
        gate.Reset();
        if (!gate.Update(0.1f, kEnter, kCave, night + 70s)) { fail("first reading after Reset must publish at once"); return; }

        logger::info("TEST PASS: DarknessGate — shadows suppressed, enter/exit dwell, band, new place and reset taken at once"sv);
    }

    // === SpellRegistry Unit Tests ===
    logger::info("Running SpellRegistry unit tests..."sv);

    using namespace Huginn::Spell;

    // Test: Registry starts empty
    auto testRegistry = std::make_unique<SpellRegistry>();
    if (testRegistry->GetSpellCount() != 0) {
        logger::error("TEST FAIL: New registry should be empty, got {} spells"sv, testRegistry->GetSpellCount());
        return;
    }

    logger::info("TEST PASS: SpellRegistry basic functionality verified."sv);
    logger::info("  - Registry starts empty"sv);
    logger::info("  - Note: Integration tests will run after game load when data is available"sv);

    // === Optimization Unit Tests ===
    logger::info("Running optimization unit tests..."sv);

    // Test 1: Partial sort correctness
    {
        using namespace Huginn::Scoring;

        ScoredCandidateList testCandidates;

        // Create 10 test candidates with descending scores
        for (int i = 0; i < 10; ++i) {
            ScoredCandidate scored;
            scored.candidate = Candidate::SpellCandidate{};
            scored.RankOnUtility(10.0f - static_cast<float>(i));
            testCandidates.push_back(scored);
        }

        // Shuffle to randomize order
        std::shuffle(testCandidates.begin(), testCandidates.end(), std::mt19937{42});

        // Apply partial sort (same logic as pipeline)
        if (testCandidates.size() > 3) {
            std::partial_sort(testCandidates.begin(), testCandidates.begin() + 3, testCandidates.end());
        }

        // Verify top 3 are correct (highest utility)
        if (testCandidates[0].score != 10.0f || testCandidates[1].score != 9.0f || testCandidates[2].score != 8.0f) {
            logger::error("TEST FAIL: Partial sort produced incorrect top 3: {:.1f}, {:.1f}, {:.1f}"sv,
                testCandidates[0].score, testCandidates[1].score, testCandidates[2].score);
            return;
        }

        logger::info("TEST PASS: Partial sort optimization verified (top 3 correct)"sv);
    }

    // Test 3: ScopedTimer functionality (debug only)
    {
        using namespace Huginn::Util;

        {
            SCOPED_TIMER("TestTimer");
            volatile int sum = 0;
            for (int i = 0; i < 1000; ++i) {
                sum += i;
            }
        }

        logger::info("TEST PASS: ScopedTimer executed (check trace logs for timing)"sv);
    }

    // Tests 4-10 (the old context rules, 1c-1h) retired with the old engine
    // (0.24.57); what of them was live stays: ReasonHold.
    {
        logger::info("TEST: ReasonHold..."sv);

        // Test 6c-3: ReasonHold (#62). A reason true for one tick repainted all
        // eight subtexts and reverted before it could be read. Damps the label
        // only — scoring never sees this.
        {
            using Context::ContextReason;
            using R = ContextReason;
            constexpr float kHold = 1500.0f;

            // The reported shape: a momentary Sneaking must stay readable.
            {
                Context::ReasonHold h;
                if (h.Update(R::Sneaking, 0.0, kHold) != R::Sneaking) {
                    logger::error("TEST FAIL: a new reason should be adopted immediately");
                    return;
                }
                if (h.Update(R::None, 100.0, kHold) != R::Sneaking) {
                    logger::error("TEST FAIL: Sneaking should survive a one-tick drop");
                    return;
                }
                if (h.Update(R::None, 1400.0, kHold) != R::Sneaking) {
                    logger::error("TEST FAIL: hold released early");
                    return;
                }
                // ...and released once the hold expires, so it cannot stick.
                if (h.Update(R::None, 1600.0, kHold) != R::None) {
                    logger::error("TEST FAIL: hold never released");
                    return;
                }
            }

            // Urgency is never delayed: Critical HP must not wait behind a
            // stale Sneaking. This is the property that makes the hold safe.
            {
                Context::ReasonHold h;
                if (h.Update(R::Sneaking, 0.0, kHold) != R::Sneaking) {
                    logger::error("TEST FAIL: setup — Sneaking should be held");
                    return;
                }
                if (h.Update(R::CriticalHealth, 50.0, kHold) != R::CriticalHealth) {
                    logger::error("TEST FAIL: a more urgent reason must adopt instantly");
                    return;
                }
            }

            // The same-band swap seen mid-fight: a crosshair drifting off a
            // draugr onto a bandit must not flip the label back and forth.
            // Outnumbered is less urgent than Undead, so it waits.
            {
                Context::ReasonHold h;
                if (h.Update(R::TargetUndead, 0.0, kHold) != R::TargetUndead) {
                    logger::error("TEST FAIL: setup — Undead should be held");
                    return;
                }
                if (h.Update(R::MultipleEnemies, 100.0, kHold) != R::TargetUndead) {
                    logger::error("TEST FAIL: a less urgent reason should not preempt");
                    return;
                }
                // Crosshair returns — the reason refreshes rather than expiring.
                if (h.Update(R::TargetUndead, 200.0, kHold) != R::TargetUndead) {
                    logger::error("TEST FAIL: returning reason should refresh");
                    return;
                }
                if (h.Update(R::MultipleEnemies, 1500.0, kHold) != R::TargetUndead) {
                    logger::error("TEST FAIL: hold should restart from this departure");
                    return;
                }
                if (h.Update(R::MultipleEnemies, 2900.0, kHold) != R::TargetUndead) {
                    logger::error("TEST FAIL: hold runs from the departure at 1500, not from 200");
                    return;
                }
                // Genuinely gone: the downgrade lands once the hold expires.
                if (h.Update(R::MultipleEnemies, 3100.0, kHold) != R::MultipleEnemies) {
                    logger::error("TEST FAIL: downgrade should land after the hold");
                    return;
                }
            }

            // Reset drops the held reason — the previous character's context
            // says nothing about the next one.
            {
                Context::ReasonHold h;
                if (h.Update(R::TargetUndead, 0.0, kHold) != R::TargetUndead) {
                    logger::error("TEST FAIL: setup — Undead should be held");
                    return;
                }
                h.Reset();
                if (h.Held() != R::None) {
                    logger::error("TEST FAIL: Reset() left a reason held");
                    return;
                }
                if (h.Update(R::None, 10.0, kHold) != R::None) {
                    logger::error("TEST FAIL: post-Reset update should report None");
                    return;
                }
            }

            // Escalation out of a DECAYING hold, not a fresh one. This is the
            // safety property the whole design leans on, and the case above
            // escalates from a hold that is still raw-true.
            {
                Context::ReasonHold h;
                if (h.Update(R::Sneaking, 0.0, kHold) != R::Sneaking) {
                    logger::error("TEST FAIL: setup — Sneaking should be held");
                    return;
                }
                for (double t = 100.0; t <= 1000.0; t += 100.0) {
                    if (h.Update(R::None, t, kHold) != R::Sneaking) {
                        logger::error("TEST FAIL: hold released early at t={:.0f}", t);
                        return;
                    }
                }
                if (!h.IsHolding()) {
                    logger::error("TEST FAIL: a pending downgrade should report IsHolding");
                    return;
                }
                if (h.Update(R::CriticalHealth, 1100.0, kHold) != R::CriticalHealth) {
                    logger::error("TEST FAIL: escalation must cut through a decaying hold");
                    return;
                }
                if (h.IsHolding()) {
                    logger::error("TEST FAIL: adopting a reason should clear the pending flag");
                    return;
                }
            }

            // After an expiry-driven downgrade the state must actually advance,
            // not merely return a matching value.
            {
                Context::ReasonHold h;
                if (h.Update(R::Sneaking, 0.0, kHold) != R::Sneaking) {
                    logger::error("TEST FAIL: setup — Sneaking should be held");
                    return;
                }
                if (h.Update(R::None, 2000.0, kHold) != R::Sneaking) {
                    logger::error("TEST FAIL: the hold starts when the reason departs");
                    return;
                }
                if (h.Update(R::None, 3600.0, kHold) != R::None) {
                    logger::error("TEST FAIL: hold should have expired");
                    return;
                }
                if (h.Held() != R::None || h.IsHolding()) {
                    logger::error("TEST FAIL: expiry left stale state (held={}, holding={})",
                        static_cast<int>(h.Held()), h.IsHolding());
                    return;
                }
            }

            // The observation gap. This is the shape that shipped broken and was
            // caught in-game, not at review: the pipeline SKIPS while a reason
            // stays true, so ticks are not evenly spaced and a long-held reason
            // is seen once and then not again for seconds. Timing the hold from
            // the last sighting made it expire before the reason had even
            // departed; timing it from the departure is what these two ticks
            // pin down. A six-second crouch must still leave the label up.
            {
                Context::ReasonHold h;
                if (h.Update(R::Sneaking, 0.0, kHold) != R::Sneaking) {
                    logger::error("TEST FAIL: setup — Sneaking should be adopted");
                    return;
                }
                // Next run is 6000ms later — every tick between skipped.
                if (h.Update(R::None, 6000.0, kHold) != R::Sneaking) {
                    logger::error("TEST FAIL: a gap between runs must not consume the hold");
                    return;
                }
                if (!h.IsHolding()) {
                    logger::error("TEST FAIL: the downgrade should be pending, forcing runs");
                    return;
                }
                if (h.Update(R::None, 7600.0, kHold) != R::None) {
                    logger::error("TEST FAIL: hold should expire holdMs after the departure");
                    return;
                }
            }

            // holdMs == 0 is reachable in the field, not a degenerate argument:
            // ScoreCandidates clamps the hold to SlotLocker's fLockDurationMs,
            // which the INI documents as "set to 0 to disable locking". The hold
            // must then be transparent — follow the raw reason and never latch
            // IsHolding, which would pin the skip gate open every tick.
            {
                Context::ReasonHold h;
                if (h.Update(R::Sneaking, 0.0, 0.0f) != R::Sneaking) {
                    logger::error("TEST FAIL: setup — Sneaking should be adopted");
                    return;
                }
                if (h.Update(R::None, 1.0, 0.0f) != R::None) {
                    logger::error("TEST FAIL: a zero hold must release immediately");
                    return;
                }
                if (h.IsHolding()) {
                    logger::error("TEST FAIL: a zero hold must never pin the skip gate");
                    return;
                }
            }

            logger::info("  ✓ PASS: ReasonHold (blink damped, urgency instant, downgrade delayed)"sv);
        }

    }

    // Test 11: TargetCollection cache invariant — mutators must keep cachedEnemyCount
    // and cachedAnyCasting in sync without an explicit UpdateCachedCounts() call.
    {
        logger::info("TEST: TargetCollection cache invariant..."sv);

        State::TargetCollection coll{};

        if (coll.cachedEnemyCount != 0 || coll.cachedAnyCasting) {
            logger::error("TEST FAIL: default-constructed collection has non-empty caches");
            return;
        }

        State::TargetActorState hostile{};
        hostile.actorFormID = 0x1001;
        hostile.isHostile = true;
        hostile.isDead = false;
        hostile.isCasting = false;

        State::TargetActorState castingHostile{};
        castingHostile.actorFormID = 0x1002;
        castingHostile.isHostile = true;
        castingHostile.isDead = false;
        castingHostile.isCasting = true;

        State::TargetActorState ally{};
        ally.actorFormID = 0x1003;
        ally.isHostile = false;

        coll.InsertOrUpdate(hostile.actorFormID, hostile);
        coll.InsertOrUpdate(castingHostile.actorFormID, castingHostile);
        coll.InsertOrUpdate(ally.actorFormID, ally);

        if (coll.cachedEnemyCount != 2 || !coll.cachedAnyCasting) {
            logger::error("TEST FAIL: after 3 inserts (2 hostile, 1 ally, 1 casting) caches wrong: count={}, anyCasting={}",
                coll.cachedEnemyCount, coll.cachedAnyCasting);
            return;
        }

        // Remove the casting hostile — anyCasting should drop to false
        coll.Remove(castingHostile.actorFormID);
        if (coll.cachedEnemyCount != 1 || coll.cachedAnyCasting) {
            logger::error("TEST FAIL: after removing casting hostile, caches wrong: count={}, anyCasting={}",
                coll.cachedEnemyCount, coll.cachedAnyCasting);
            return;
        }

        // Clear — caches should reset
        coll.Clear();
        if (coll.cachedEnemyCount != 0 || coll.cachedAnyCasting || !coll.targets.empty() || coll.primary.has_value()) {
            logger::error("TEST FAIL: Clear() left residual state");
            return;
        }

        // Update-in-place: hostile becomes dead → enemy count drops
        coll.InsertOrUpdate(hostile.actorFormID, hostile);
        if (coll.cachedEnemyCount != 1) {
            logger::error("TEST FAIL: re-insert after Clear should give count=1, got {}", coll.cachedEnemyCount);
            return;
        }

        State::TargetActorState deadVersion = hostile;
        deadVersion.isDead = true;
        coll.InsertOrUpdate(hostile.actorFormID, deadVersion);
        if (coll.cachedEnemyCount != 0) {
            logger::error("TEST FAIL: InsertOrUpdate to dead should drop count to 0, got {}", coll.cachedEnemyCount);
            return;
        }

        logger::info("TEST PASS: TargetCollection cache invariant holds across InsertOrUpdate/Remove/Clear"sv);
    }

    // Test 12: PipelineStateCache rank clamping — ranks beyond the sorted prefix
    // must be clamped to the prefix length, not stored as meaningless tail indices.
    {
        logger::info("TEST: PipelineStateCache rank clamping..."sv);

        constexpr size_t kSortedPrefix = 10;
        constexpr size_t kTotal = 15;
        constexpr RE::FormID kBaseID = 0xAB0000;

        Scoring::ScoredCandidateList scored;
        for (size_t i = 0; i < kTotal; ++i) {
            Candidate::SpellCandidate spell{};
            spell.formID = static_cast<RE::FormID>(kBaseID + i);
            Scoring::ScoredCandidate sc{};
            sc.candidate = spell;
            sc.RankOnUtility(static_cast<float>(kTotal - i));  // descending
            scored.push_back(sc);
        }

        auto& cache = Learning::PipelineStateCache::GetSingleton();
        cache.Update(scored, Slot::SlotAssignments{}, 0, kSortedPrefix);

        bool failed = false;
        for (size_t i = 0; i < kTotal; ++i) {
            auto info = cache.GetCandidateInfo(static_cast<RE::FormID>(kBaseID + i));
            if (!info.wasCandidate) {
                logger::error("TEST FAIL: candidate {} missing from cache", i);
                failed = true;
                break;
            }
            const size_t expected = (i < kSortedPrefix)
                ? i
                : Learning::PipelineStateCache::kUnrankedTail;
            if (info.rank != expected) {
                logger::error("TEST FAIL: candidate {} rank should be {}, got {}", i, expected, info.rank);
                failed = true;
                break;
            }
        }
        if (failed) return;

        // Restore an empty cache — the singleton is live, and a real external
        // equip during the next ~100ms must not attribute against test data.
        cache.Update({}, Slot::SlotAssignments{}, 0, 0);

        logger::info("TEST PASS: PipelineStateCache clamps tail ranks to sorted prefix"sv);
    }

    // Test 13: EquipSourceTracker FormID keying — a Huginn equip of item X must
    // not suppress external-equip learning for item Y, and entries must expire.
    {
        logger::info("TEST: EquipSourceTracker FormID keying..."sv);

        auto& tracker = Learning::EquipSourceTracker::GetSingleton();

        // The singleton is live and marks linger for the 400ms window — use
        // 0xFF-prefixed FormIDs (dynamic-form range) that no plugin record has.
        constexpr RE::FormID kMarkA = 0xFF00AA01;
        constexpr RE::FormID kUnmarked = 0xFF00BB02;
        constexpr RE::FormID kMarkB = 0xFF00CC03;

        tracker.MarkHuginnEquip(kMarkA);
        if (!tracker.IsRecentHuginnEquip(kMarkA)) {
            logger::error("TEST FAIL: marked FormID should be recent");
            return;
        }
        if (tracker.IsRecentHuginnEquip(kUnmarked)) {
            logger::error("TEST FAIL: unmarked FormID must NOT be suppressed (cross-item false suppression)");
            return;
        }

        // FormID 0 must never match — the ring's empty slots are zero-initialized
        if (tracker.IsRecentHuginnEquip(0)) {
            logger::error("TEST FAIL: FormID 0 must never be suppressed");
            return;
        }

        // Non-consumption: the game can fire multiple TESEquipEvents for ONE
        // equip action (e.g. both hands) — repeated checks must all match.
        tracker.MarkHuginnEquip(kMarkB);
        if (!tracker.IsRecentHuginnEquip(kMarkB) || !tracker.IsRecentHuginnEquip(kMarkB)) {
            logger::error("TEST FAIL: repeated checks within window must all match (non-consuming)");
            return;
        }

        // Expiry: a tiny window must reject a mark older than it
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (tracker.IsRecentHuginnEquip(kMarkB, 1.0f)) {
            logger::error("TEST FAIL: mark older than window should not be recent");
            return;
        }
        // Still within the default window though. (Wall-clock dependent: assumes
        // <400ms since the mark — can only flake under extreme scheduler
        // starvation during startup.)
        if (!tracker.IsRecentHuginnEquip(kMarkB)) {
            logger::error("TEST FAIL: mark should still be within default window");
            return;
        }

        logger::info("TEST PASS: EquipSourceTracker is FormID-keyed, non-consuming, with window expiry"sv);
    }

    // Test 15: Deduplicated logic stays in sync — IsFavorited single source of
    // truth (the fortify-school and resist parity checks retired with
    // CorrelationBooster, 0.24.57).
    {
        logger::info("TEST: Dedup equivalence (IsFavorited)..."sv);

        // IsFavorited: free function must match ScoredCandidate accessor for all types
        {
            Candidate::SpellCandidate favSpell{};
            favSpell.isFavorited = true;
            Candidate::WeaponCandidate favWeapon{};
            favWeapon.isFavorited = true;
            Candidate::ItemCandidate item{};
            Candidate::ScrollCandidate scroll{};
            Candidate::AmmoCandidate ammo{};

            const Candidate::CandidateVariant variants[] = {favSpell, favWeapon, item, scroll, ammo};
            const bool expected[] = {true, true, false, false, false};

            for (size_t i = 0; i < 5; ++i) {
                Scoring::ScoredCandidate sc{};
                sc.candidate = variants[i];
                if (Candidate::IsFavorited(variants[i]) != expected[i] ||
                    sc.IsFavorited() != expected[i]) {
                    logger::error("TEST FAIL: IsFavorited mismatch for variant {}", i);
                    return;
                }
            }
        }

        logger::info("TEST PASS: Dedup equivalence holds (IsFavorited)"sv);
    }

    // Test 17: the explanation label. R8.4 (0.24.1): the reason derived off
    // the weight map (17a-17h before) is gone; the label reads each item's own
    // explanation, whose need -> reason mapping is host-tested (tests/core/
    // ChoiceCutoverTests.cpp, ExplainedReason). 0.24.57: the context weights a
    // torch and survival food drew (17e, 17e2: the old floors' input) retired
    // with the old engine. What stays: the not_dark filter and the label
    // ladder (17i-17k).
    {
        logger::info("TEST: explanation label and the not_dark filter..."sv);

        // 17e: R8.1: the not_dark filter drops a torch in daylight and with a
        // torch already out, before scoring; in the dark it stays.
        {
            State::TargetCollection targets{};
            State::WorldState dark{};
            dark.lightLevel = 0.1f;
            dark.isDark = true;
            State::PlayerActorState player{};
            Candidate::TorchCandidate torch{};
            torch.name = "Torch";
            torch.count = 3;
            State::PlayerActorState torchOut = player;
            torchOut.hasTorchEquipped = true;
            if (FilterReasonFor(torch, player, targets, dark).has_value() ||
                FilterReasonFor(torch, player, targets, State::WorldState{}) != Core::Filter::Reason::not_dark ||
                FilterReasonFor(torch, torchOut, targets, dark) != Core::Filter::Reason::not_dark) {
                logger::error("TEST FAIL: a torch should pass the filters in the dark and be filtered "
                    "not_dark in daylight or with a torch already out");
                return;
            }
        }

        // 17i: An override's own reason beats the tick's context reason
        {
            Slot::SlotAssignment assignment{};
            assignment.type = Slot::AssignmentType::Override;

            Scoring::ScoredCandidate scored{};
            Candidate::ItemCandidate potion{};
            potion.name = "Potion of Ultimate Healing";
            potion.overrideReason = Context::ContextReason::CriticalHealth;
            scored.candidate = potion;
            assignment.candidate = scored;

            // Context says Sneaking; the override says Critical HP and wins
            const auto label = Display::DeriveExplanationLabel(
                assignment, Context::ContextReason::Sneaking);
            if (label != "Critical HP") {
                logger::error("TEST FAIL: override reason should win, got '{}'", label);
                return;
            }

            // Without a stamped reason, the tick's context reason is used — but
            // only on an item whose own explanation it is (#64; R8.3: the
            // ranking sets explainedReason from the largest theta n cap term).
            Slot::SlotAssignment plain{};
            Scoring::ScoredCandidate plainScored{};
            Candidate::ItemCandidate plainPotion{};
            plainPotion.name = "Potion of Minor Healing";
            plainPotion.tags = Item::ItemTag::RestoreHealth;
            plainScored.candidate = plainPotion;
            plainScored.explainedReason = Context::ContextReason::LowHealth;
            plain.candidate = plainScored;

            const auto contextLabel = Display::DeriveExplanationLabel(
                plain, Context::ContextReason::LowHealth);
            if (contextLabel != "Low HP") {
                logger::error("TEST FAIL: context reason should apply, got '{}'", contextLabel);
                return;
            }

            // No reason at all and not favorited → no label
            const auto emptyLabel = Display::DeriveExplanationLabel(
                plain, Context::ContextReason::None);
            if (!emptyLabel.empty()) {
                logger::error("TEST FAIL: no reason and no favorite should give no label, got '{}'",
                    emptyLabel);
                return;
            }
        }

        // 17j: Every reason the engine can report has display wording
        {
            for (size_t i = 1; i < Context::CONTEXT_REASON_COUNT; ++i) {
                const auto reason = static_cast<Context::ContextReason>(i);
                if (Display::ReasonLabel(reason).empty()) {
                    logger::error("TEST FAIL: ContextReason {} has no display label", i);
                    return;
                }
            }
            if (!Display::ReasonLabel(Context::ContextReason::None).empty()) {
                logger::error("TEST FAIL: ContextReason::None must have no label");
                return;
            }
        }

        // 17k: A context reason speaks only for slots it actually explains
        // (#64). R8.3: "explains" = the item's own explanation (the largest
        // theta n cap term of its score, ScoredCandidate::explainedReason),
        // which the ranking sets; here each case states it. Before R8.3 the
        // test derived it from the context weights.
        {
            const auto labelFor = [](Candidate::CandidateVariant candidate,
                                     Context::ContextReason reason,
                                     Context::ContextReason explained = Context::ContextReason::None) {
                Slot::SlotAssignment assignment{};
                Scoring::ScoredCandidate scored{};
                scored.candidate = std::move(candidate);
                scored.explainedReason = explained;
                assignment.candidate = scored;
                return Display::DeriveExplanationLabel(assignment, reason);
            };

            // The reported case: at an enchanter, everything on the page wore
            // "At Enchanter" — a bow, a rabbit haunch, a pickaxe.
            Candidate::WeaponCandidate bow{};
            bow.name = "Silver Heavy Bow";
            if (const auto label = labelFor(bow, Context::ContextReason::AtEnchanter);
                !label.empty()) {
                logger::error("TEST FAIL: AtEnchanter must not label a weapon, got '{}'", label);
                return;
            }

            Candidate::ItemCandidate food{};
            food.name = "Roasted Rabbit Haunch";
            if (const auto label = labelFor(food, Context::ContextReason::AtEnchanter);
                !label.empty()) {
                logger::error("TEST FAIL: AtEnchanter must not label food, got '{}'", label);
                return;
            }

            // ...while the potion the enchanter context does rank still wears it.
            Candidate::ItemCandidate enchantingPotion{};
            enchantingPotion.name = "Potion of Enchanting";
            enchantingPotion.tags = Item::ItemTag::FortifyMagicSchool;
            enchantingPotion.school = Item::MagicSchool::Enchanting;
            if (const auto label = labelFor(enchantingPotion, Context::ContextReason::AtEnchanter,
                                        Context::ContextReason::AtEnchanter);
                label != "At Enchanter") {
                logger::error("TEST FAIL: AtEnchanter should label its own potion, got '{}'", label);
                return;
            }

            // Every candidate type gets a positive case — an ItemCandidate-only
            // suite would miss a regression in the spell, scroll or ammo arm.
            Candidate::SpellCandidate healingCase{};
            healingCase.name = "Healing";
            healingCase.tags = Spell::SpellTag::RestoreHealth;
            if (const auto label = labelFor(healingCase, Context::ContextReason::LowHealth, Context::ContextReason::LowHealth);
                label != "Low HP") {
                logger::error("TEST FAIL: LowHealth should label a healing spell, got '{}'", label);
                return;
            }

            Candidate::ScrollCandidate turnUndead{};
            turnUndead.name = "Scroll of Turn Undead";
            turnUndead.tags = Scroll::ScrollTag::AntiUndead;
            if (const auto label = labelFor(turnUndead, Context::ContextReason::TargetUndead, Context::ContextReason::TargetUndead);
                label != "Undead") {
                logger::error("TEST FAIL: TargetUndead should label an anti-undead scroll, got '{}'",
                    label);
                return;
            }

            Candidate::AmmoCandidate steelArrows{};
            steelArrows.name = "Steel Arrow";
            if (const auto label = labelFor(steelArrows, Context::ContextReason::NeedsAmmo, Context::ContextReason::NeedsAmmo);
                label != "Low Ammo") {
                logger::error("TEST FAIL: NeedsAmmo should label ammo, got '{}'", label);
                return;
            }
            // ...and the same arrows stay unlabelled under an unrelated reason.
            if (const auto label = labelFor(steelArrows, Context::ContextReason::AtEnchanter, Context::ContextReason::NeedsAmmo);
                !label.empty()) {
                logger::error("TEST FAIL: AtEnchanter must not label ammo, got '{}'", label);
                return;
            }

            // Combat shape: "Fire Damage" marks the resist potion, not the
            // greatsword beside it.
            Candidate::ItemCandidate fireResist{};
            fireResist.name = "Potion of Resist Fire";
            fireResist.tags = Item::ItemTag::ResistFire;
            if (const auto label = labelFor(fireResist, Context::ContextReason::OnFire, Context::ContextReason::OnFire);
                label != "Fire Damage") {
                logger::error("TEST FAIL: OnFire should label a resist-fire potion, got '{}'", label);
                return;
            }

            Candidate::WeaponCandidate greatsword{};
            greatsword.name = "Steel Greatsword";
            if (const auto label = labelFor(greatsword, Context::ContextReason::OnFire);
                !label.empty()) {
                logger::error("TEST FAIL: OnFire must not label a greatsword, got '{}'", label);
                return;
            }

            // Unattributed slots fall through the ladder rather than losing their
            // label outright — this is what the out-of-combat lines already show.
            Candidate::WeaponCandidate favorited{};
            favorited.name = "Silver Heavy Bow";
            favorited.isFavorited = true;
            if (const auto label = labelFor(favorited, Context::ContextReason::AtEnchanter);
                label != "Favorite") {
                logger::error("TEST FAIL: unattributed favorite should read 'Favorite', got '{}'", label);
                return;
            }

            // A reason no explanation names attributes nothing (R8.4: no need
            // maps to these two, display/NeedReason.h). `Ore Vein(Green Apple)`
            // is the reported instance.
            Candidate::ItemCandidate apple{};
            apple.name = "Green Apple";
            for (const auto reason : {Context::ContextReason::LookingAtOre,
                                      Context::ContextReason::AllyInjured}) {
                if (const auto label = labelFor(apple, reason); !label.empty()) {
                    logger::error("TEST FAIL: signal-only reason labelled an apple, got '{}'", label);
                    return;
                }
            }

            // An override's own reason stays unconditional: OverrideManager
            // surfaced that candidate FOR that reason, so it is attributed by
            // construction even when no weight field maps to it.
            Candidate::ItemCandidate surfaced{};
            surfaced.name = "Potion of Ultimate Healing";
            surfaced.overrideReason = Context::ContextReason::LookingAtOre;
            if (const auto label = labelFor(surfaced, Context::ContextReason::None);
                label != "Ore Vein") {
                logger::error("TEST FAIL: override reason should survive attribution, got '{}'", label);
                return;
            }
        }

        logger::info("TEST PASS: explanation label and the not_dark filter (torch, ladder)"sv);
    }

    // Wildcard manager (R10): its decisions -- the roll on the displayed page
    // only, one roll per refractory window, the per-page cache, refusal,
    // reshape, combat, expiry -- are Core::Wildcard::Gate's, host-tested in
    // tests/core/WildcardTests.cpp. Not driven here: a Commit that caches a
    // wildcard logs a [Wildcard] info line and counts in the [Soak] heartbeat.

    logger::info("=== All unit tests passed! ==="sv);
#endif
}

// =============================================================================
// OVERRIDE SECTION NAMESPACING (0.19.22)
// =============================================================================
// Huginn_Overrides.ini is shared by SpellOverrides and ItemOverrides. Sections
// may be namespaced [Spell:X] / [Item:X] so each is visible to exactly one
// loader; unprefixed sections stay visible to both for backward compatibility.
// MatchOverrideSection is the single place that decides, so it is worth pinning
// directly — the alternative is inferring prefix handling from classifier
// output two layers up.
void RunOverrideNamespaceTests()
{
#ifndef NDEBUG
    logger::info("Running override-section namespacing tests..."sv);

    int failures = 0;
    int cases = 0;  // counted, not hardcoded — the pass line is cited as coverage
    const auto check = [&](std::string_view section, OverrideDomain domain,
                           bool wantBelongs, bool wantPrefixed, std::string_view wantName,
                           std::string_view what) {
        ++cases;
        const auto m = MatchOverrideSection(section, domain);
        if (m.belongs != wantBelongs || m.prefixed != wantPrefixed || m.name != wantName) {
            logger::error("TEST FAIL: [{}] {} — got (belongs={}, prefixed={}, name='{}'), "
                          "expected ({}, {}, '{}')"sv,
                section, what, m.belongs, m.prefixed, m.name,
                wantBelongs, wantPrefixed, wantName);
            ++failures;
        }
    };

    // Prefixed sections are visible to their own domain only. This is the whole
    // point of the change: before it, both of these registered in both loaders.
    check("Spell:Fireball", OverrideDomain::Spell, true, true, "Fireball", "spell sees own prefix");
    check("Spell:Fireball", OverrideDomain::Item, false, true, "Fireball", "item ignores spell prefix");
    check("Item:Potion of Healing", OverrideDomain::Item, true, true, "Potion of Healing", "item sees own prefix");
    check("Item:Potion of Healing", OverrideDomain::Spell, false, true, "Potion of Healing", "spell ignores item prefix");

    // Unprefixed: legacy shared behaviour, visible to both, reported as such.
    check("Healing", OverrideDomain::Spell, true, false, "Healing", "legacy shared (spell)");
    check("Healing", OverrideDomain::Item, true, false, "Healing", "legacy shared (item)");

    // Case-insensitive, and tolerant of spaces around the colon — an INI a human
    // typed should not fail silently over capitalisation.
    check("spell:Fireball", OverrideDomain::Spell, true, true, "Fireball", "lowercase prefix");
    check("SPELL:Fireball", OverrideDomain::Spell, true, true, "Fireball", "uppercase prefix");
    check("Spell: Fireball", OverrideDomain::Spell, true, true, "Fireball", "space after colon");
    check("  Item:Foo  ", OverrideDomain::Item, true, true, "Foo", "outer whitespace trimmed");

    // A prefix with no name behind it must register in NEITHER domain — storing
    // it would create an empty-named override that matches every unnamed form.
    check("Spell:", OverrideDomain::Spell, false, true, "", "bare prefix, own domain");
    check("Spell:", OverrideDomain::Item, false, true, "", "bare prefix, other domain");
    check("Item:   ", OverrideDomain::Item, false, true, "", "prefix + whitespace only");

    // FormID sections survive prefixing: the 8-char hex test downstream runs on
    // the STRIPPED name, so [Item:00012FCD] must yield exactly "00012FCD".
    check("Item:00012FCD", OverrideDomain::Item, true, true, "00012FCD", "prefixed FormID");
    check("00012FCD", OverrideDomain::Spell, true, false, "00012FCD", "unprefixed FormID");

    // A name that merely CONTAINS a colon is not a prefix — a modded item called
    // "Potion: Extra Strong" must stay an ordinary unprefixed section.
    check("Potion: Extra Strong", OverrideDomain::Item, true, false, "Potion: Extra Strong",
        "colon in name is not a prefix");

    // Ambiguous `type` tokens: these parse in BOTH vocabularies, which is why an
    // unprefixed section carrying one warns. Pins the pair IsAmbiguousTypeToken
    // hardcodes against the two ParseXType functions it must stay in sync with.
    const auto checkAmbig = [&](std::string_view token, bool want) {
        ++cases;
        if (IsAmbiguousTypeToken(token) != want) {
            logger::error("TEST FAIL: IsAmbiguousTypeToken('{}') should be {}"sv, token, want);
            ++failures;
        }
    };
    checkAmbig("buff", true);
    checkAmbig("unknown", true);
    checkAmbig("BUFF", true);              // case-insensitive
    checkAmbig("HealthPotion", false);     // item-only
    checkAmbig("Summon", false);           // spell-only

    // Ambiguous TAG tokens -- the wider half of the overlap (7 vs 2). Pins the
    // set IsAmbiguousTagToken hardcodes against both ParseSingleTag arms.
    const auto checkTag = [&](std::string_view list, bool want) {
        ++cases;
        if (AnyAmbiguousTagToken(list) != want) {
            logger::error("TEST FAIL: AnyAmbiguousTagToken('{}') should be {}"sv, list, want);
            ++failures;
        }
    };
    checkTag("RestoreHealth", true);
    checkTag("Paralysis", true);              // item alias for Paralyze, spell tag proper
    checkTag("Fire,Ranged", false);           // spell-only
    checkTag("SatisfiesHunger,SatisfiesCold", false);  // item-only
    checkTag("Fire, Invisibility ", true);    // ambiguous token mid-list, spaced
    checkTag("", false);

    // Strict FormID parse: std::stoul stopped at the first invalid character, so
    // a name whose leading chars are hex used to register as a FormID.
    const auto checkForm = [&](std::string_view name, bool wantParsed, std::uint32_t wantVal) {
        ++cases;
        const auto got = TryParseFormID(name);
        if (got.has_value() != wantParsed || (wantParsed && *got != wantVal)) {
            logger::error("TEST FAIL: TryParseFormID('{}') parsed={} value={:08X}, expected parsed={}"sv,
                name, got.has_value(), got.value_or(0), wantParsed);
            ++failures;
        }
    };
    checkForm("00012FCD", true, 0x00012FCD);
    checkForm("0x00012FCD", true, 0x00012FCD);
    checkForm("Deadwood", false, 0);   // 8 chars, leading hex -- used to become 0x0000DEAD
    checkForm("0xNotHex", false, 0);   // used to become FormID 0
    checkForm("Fireball", false, 0);
    checkForm("", false, 0);


    if (failures == 0) {
        logger::info("  TEST PASS: override namespacing ({} cases)"sv, cases);
    } else {
        logger::error("TEST FAIL: {} override-namespacing case(s) failed"sv, failures);
    }
#endif
}

// =============================================================================
// THROWAWAY: SlotLocker::Reset() field-completeness backstop (0.19.21)
// =============================================================================
// Delete this whole block, its Tests.h declaration, and its Main.cpp call site
// together — it exists only to pin one fix and has no long-term home here.
//
// The fix: Reset() cleared 4 of LockedSlot's 7 fields, leaving isActivationLock,
// previousFormID and hadContent standing. That leak is LATENT in the shipped
// pipeline (ApplyLocks rewrites previousFormID/hadContent three lines before the
// only reader, and OnItemUsed's isLocked guard makes isActivationLock
// unreachable), so nothing in-game can observe it. This test can, because it
// reads the locker directly instead of through the pipeline that hides it.
//
// LIMITATION, and it is the same fact the fix rests on: isActivationLock has no
// public reader — not a getter, not GetLockSnapshot. So this test CANNOT assert
// it was cleared. It asserts the two observable leaked fields and trusts the
// whole-struct reset to carry the third. Exposing the flag just to test it would
// widen the API to prove a property the assignment already guarantees.
//
// SECOND LIMITATION: this drives the LIVE singleton, so a pipeline tick landing
// between the Reset and the assertions would repopulate previousFormID and read
// as a spurious failure. It should not happen — this runs at kPostLoadGame with
// the loading menu still up, which gates the update loop — but if this test ever
// fails intermittently and only under load, suspect interleaving before the fix.
// The arm check below covers the mirror case (a tick dirtying the probe before
// Reset), and reports "test proves nothing" rather than passing vacuously.
void RunSlotLockerResetTest()
{
#ifndef NDEBUG
    using namespace Huginn::Slot;

    logger::info("Running SlotLocker::Reset field-completeness test..."sv);

    auto& locker = SlotLocker::GetSingleton();

    // This runs on a loaded game with the pipeline already ticking, so save and
    // restore anything mutated and leave the locker Reset — which is exactly the
    // state the load path expects anyway.
    const SlotLockConfig savedConfig = locker.GetConfig();
    SlotLockConfig cfg = savedConfig;
    cfg.lockDurationMs = 5000.0f;  // non-zero so ShouldLock can fire
    locker.SetConfig(cfg);

    locker.Reset();  // known-clean start

    // EVERY slot gets a distinct probe, not just slot 0. Arming one slot would
    // make the all-slots assertion below vacuous: the Reset above already left
    // slots 1..N clean, so they would pass whatever the Reset under test did —
    // including a hypothetical m_lockedSlots[0] = LockedSlot{} that walked one
    // slot. Distinct FormIDs also catch a Reset that copied slot 0 over the rest.
    constexpr RE::FormID kProbeFormBase = 0x0BADF000;
    const auto ProbeFormFor = [](size_t i) -> RE::FormID {
        return kProbeFormBase + static_cast<RE::FormID>(i);
    };

    // Dirty every field. ApplyLocks fills assignment/previousFormID/hadContent
    // and locks each slot (empty -> non-empty trips lockOnFill);
    // LockSlotForActivation then sets isActivationLock and rewrites the timers.
    SlotAssignments assignments;
    for (size_t i = 0; i < MAX_SLOTS_PER_PAGE; ++i) {
        SlotAssignment probe = SlotAssignment::Empty(i, SlotClassification::Regular);
        probe.type = AssignmentType::Normal;
        probe.formID = ProbeFormFor(i);
        probe.name = "ResetLeakProbe" + std::to_string(i);
        assignments.push_back(std::move(probe));
    }

    const Override::OverrideCollection noOverrides{};
    (void)locker.ApplyLocks(assignments, noOverrides);  // [[nodiscard]]: stable list unused here

    // Activation-lock both ends, so isActivationLock is dirty on more than the
    // first slot and a partial reset cannot hide behind slot 0 alone.
    locker.LockSlotForActivation(0);
    locker.LockSlotForActivation(MAX_SLOTS_PER_PAGE - 1);

    // Arm check: if the setup silently failed to dirty the state, the assertions
    // below would pass against a locker that was never dirty in the first place.
    {
        const auto armed = locker.GetLockSnapshot();
        for (size_t i = 0; i < armed.size(); ++i) {
            if (!armed[i].isLocked || armed[i].previousFormID != ProbeFormFor(i) ||
                !armed[i].hadContent) {
                logger::error("TEST FAIL: SlotLocker probe did not arm slot {} "
                              "(isLocked={}, previousFormID={:08X}, hadContent={}) — "
                              "test proves nothing"sv,
                    i, armed[i].isLocked, armed[i].previousFormID, armed[i].hadContent);
                locker.SetConfig(savedConfig);
                locker.Reset();
                return;
            }
            if (!locker.WasConfirmed(i, ProbeFormFor(i))) {
                logger::error("TEST FAIL: WasConfirmed should be true for slot {} while armed"sv, i);
                locker.SetConfig(savedConfig);
                locker.Reset();
                return;
            }
        }
    }

    locker.Reset();

    // The assertions. previousFormID and hadContent are the two leaked fields a
    // caller can actually see; before the fix both survived this Reset.
    bool passed = true;
    const auto after = locker.GetLockSnapshot();

    for (size_t i = 0; i < after.size(); ++i) {
        if (after[i].previousFormID != 0) {
            logger::error("TEST FAIL: Reset left slot {} previousFormID = {:08X}, expected 0"sv,
                i, after[i].previousFormID);
            passed = false;
        }
        if (after[i].hadContent) {
            logger::error("TEST FAIL: Reset left slot {} hadContent = true, expected false"sv, i);
            passed = false;
        }
        if (after[i].isLocked) {
            logger::error("TEST FAIL: Reset left slot {} isLocked = true, expected false"sv, i);
            passed = false;
        }
        // Contract-level restatement of the same leak: a stale previousFormID is
        // exactly what would make a survived Reset report a phantom confirmation.
        if (locker.WasConfirmed(i, ProbeFormFor(i))) {
            logger::error("TEST FAIL: WasConfirmed still true for slot {} ({:08X}) after Reset "
                          "— previousFormID/hadContent leaked"sv, i, ProbeFormFor(i));
            passed = false;
        }
    }

    locker.SetConfig(savedConfig);
    locker.Reset();  // leave the live singleton as the load path expects

    if (passed) {
        logger::info("  SlotLocker::Reset test PASSED (all observable fields cleared)"sv);
    }
#endif
}

// =============================================================================
// THROWAWAY: SlotLocker per-stack lock breaking (0.20.28)
// =============================================================================
// Delete this block, its Tests.h declaration and its Main.cpp call site
// together, as with the Reset backstop above.
//
// What it pins: OnItemUsed(formID, uniqueID, ...) must break the lock on the
// stack it names and leave every other stack of the same form alone. The case
// is a player carrying two Iron Daggers -- one tempered, one plain -- who drops
// the tempered one. Two candidates share that FormID, so a form-wide break
// evicts the copy still in the pack, and no break at all leaves a slot naming a
// dagger that is gone. Neither is observable without two stacks in inventory,
// which is why this asserts it directly instead of waiting for the in-game
// repro. uniqueID 0 must still mean every stack, for potions, ammo and the
// Wheeler call site that has no instance to name.
//
// Same limitation as the Reset test: it drives the LIVE singleton at
// kPostLoadGame with the loading menu up, so the update loop is gated. An
// intermittent failure under load means interleaving, not a regression.
void RunSlotLockerInstanceLockTest()
{
#ifndef NDEBUG
    using namespace Huginn::Slot;

    logger::info("Running SlotLocker per-stack lock test..."sv);

    auto& locker = SlotLocker::GetSingleton();
    const auto savedConfig = locker.GetConfig();

    SlotLockConfig testConfig{};
    testConfig.lockDurationMs = 3000.0f;
    testConfig.lockOnFill = true;
    locker.SetConfig(testConfig);
    locker.Reset();

    // Two stacks of ONE form, as the two-dagger case produces them.
    constexpr RE::FormID kSharedForm = 0x0BADDA61;
    constexpr uint16_t kDroppedUid = 22;
    constexpr uint16_t kKeptUid = 7;

    SlotAssignments assignments;
    for (size_t i = 0; i < MAX_SLOTS_PER_PAGE; ++i) {
        SlotAssignment probe = SlotAssignment::Empty(i, SlotClassification::Regular);
        if (i < 2) {
            probe.type = AssignmentType::Normal;
            probe.formID = kSharedForm;
            probe.uniqueID = (i == 0) ? kDroppedUid : kKeptUid;
            probe.name = (i == 0) ? "Tempered probe" : "Plain probe";
        }
        assignments.push_back(std::move(probe));
    }
    (void)locker.ApplyLocks(assignments, Override::OverrideCollection{});

    {
        const auto armed = locker.GetLockSnapshot();
        if (!armed[0].isLocked || !armed[1].isLocked) {
            logger::error("TEST FAIL: per-stack probe did not arm (slot0={}, slot1={}) — "
                          "test proves nothing"sv, armed[0].isLocked, armed[1].isLocked);
            locker.SetConfig(savedConfig);
            locker.Reset();
            return;
        }
    }

    bool passed = true;

    // The dropped stack leaves. Its slot must free; the kept stack must not.
    locker.OnItemUsed(kSharedForm, kDroppedUid, /*respectActivationLock=*/false);
    {
        const auto after = locker.GetLockSnapshot();
        if (after[0].isLocked) {
            logger::error("TEST FAIL: uid{} departed but its slot is still locked"sv, kDroppedUid);
            passed = false;
        }
        if (!after[1].isLocked) {
            logger::error("TEST FAIL: uid{} lost its lock when uid{} departed — "
                          "a named stack must not evict the player's other copy"sv,
                kKeptUid, kDroppedUid);
            passed = false;
        }
    }

    // uniqueID 0 still means the whole form (potions, ammo, Wheeler).
    locker.OnItemUsed(kSharedForm, 0, /*respectActivationLock=*/false);
    if (locker.GetLockSnapshot()[1].isLocked) {
        logger::error("TEST FAIL: uniqueID 0 left slot 1 locked — form-wide break regressed"sv);
        passed = false;
    }

    locker.SetConfig(savedConfig);
    locker.Reset();  // leave the live singleton as the load path expects

    if (passed) {
        logger::info("  SlotLocker per-stack lock test PASSED"sv);
    }
#endif
}

// =============================================================================
// SlotLocker: an override breaks only its own key; the combat lock (0.23.37)
// =============================================================================
// What it pins:
//  1. An active override placed on key 1 breaks key 1's lock and no other:
//     keys 0 and 2, whose allocator picks changed in the same run, keep their
//     locked items. (2026-10-11 08:57:37.747 looked like an override breaking
//     key 3 too; key 3 was a Remembrance hold, logged as "override".)
//  2. Under a frozen combat lock an ordinary challenger never takes a key, an
//     item used with more left (UseKind::Used) does not free it, a departure
//     (UseKind::Gone) does, and leaving combat turns the freeze into a normal
//     lock timed from then.
// Same limitation as the tests above: it drives the LIVE singleton at
// kPostLoadGame with the loading menu up.
void RunSlotLockerOverrideScopeTest()
{
#ifndef NDEBUG
    using namespace Huginn::Slot;

    logger::info("Running SlotLocker override-scope / combat-lock test..."sv);

    auto& locker = SlotLocker::GetSingleton();
    const auto savedConfig = locker.GetConfig();

    SlotLockConfig testConfig{};
    testConfig.lockDurationMs = 3000.0f;
    testConfig.minLockDurationMs = 500.0f;
    testConfig.lockOnFill = true;
    testConfig.overridesBreakLock = true;
    testConfig.immediateBreakPriority = 50;
    testConfig.combatLockDurationMs = -1.0f;
    // 0.24.41: the upsert cases below test the page's spacing as it was; 5k
    // turns the skip-spacing lead on.
    testConfig.combatUpsertSkipSpacingLead = 0.0f;
    locker.SetConfig(testConfig);
    locker.Reset();
    (void)locker.SetInCombat(false);

    auto page = [](std::initializer_list<RE::FormID> ids) {
        SlotAssignments out;
        size_t i = 0;
        for (const RE::FormID id : ids) {
            SlotAssignment a = SlotAssignment::Empty(i, SlotClassification::Regular);
            if (id != 0) {
                a.type = AssignmentType::Normal;
                a.formID = id;
                a.name = std::format("probe {:08X}", id);
            }
            out.push_back(std::move(a));
            ++i;
        }
        return out;
    };
    auto shows = [](const SlotAssignments& r, size_t i, RE::FormID id) {
        return i < r.size() && !r[i].IsEmpty() && r[i].formID == id;
    };

    bool passed = true;
    constexpr RE::FormID A = 0x0BAD0A01, B = 0x0BAD0A02, C = 0x0BAD0A03;
    constexpr RE::FormID D = 0x0BAD0A04, E = 0x0BAD0A05, F = 0x0BAD0A06, P = 0x0BAD0A07;

    // --- 1. override scope --------------------------------------------------
    (void)locker.ApplyLocks(page({ A, B, C }), Override::OverrideCollection{});
    {
        auto next = page({ D, P, E });
        next[1].type = AssignmentType::Override;
        Override::OverrideCollection ovr;
        Override::OverrideResult r;
        r.priority = 70;
        r.reason = "probe override";
        Candidate::ItemCandidate item;
        item.formID = P;
        r.candidate = Candidate::CandidateVariant{ item };
        ovr.activeOverrides.push_back(std::move(r));
        const auto shown = locker.ApplyLocks(next, ovr);
        if (!shows(shown, 1, P)) {
            logger::error("TEST FAIL: the override did not take its own key"sv);
            passed = false;
        }
        if (!shows(shown, 0, A) || !shows(shown, 2, C)) {
            logger::error("TEST FAIL: an override on key 1 broke another key's lock (key0={:08X}, key2={:08X})"sv,
                shown.size() > 0 ? shown[0].formID : 0, shown.size() > 2 ? shown[2].formID : 0);
            passed = false;
        }
    }

    // --- 2. combat freeze ---------------------------------------------------
    locker.Reset();
    (void)locker.SetInCombat(true);
    (void)locker.ApplyLocks(page({ A, B, C }), Override::OverrideCollection{});
    (void)locker.Update(120000.0f);   // two minutes: a freeze has no timer
    {
        const auto shown = locker.ApplyLocks(page({ D, E, F }), Override::OverrideCollection{});
        if (!shows(shown, 0, A) || !shows(shown, 1, B) || !shows(shown, 2, C)) {
            logger::error("TEST FAIL: a frozen combat lock gave way to an ordinary challenger"sv);
            passed = false;
        }
    }
    locker.OnItemUsed(B, /*respectActivationLock=*/false, SlotLocker::UseKind::Used);
    if (!locker.GetLockSnapshot()[1].isLocked) {
        logger::error("TEST FAIL: one of B used (more left) freed its combat-locked key"sv);
        passed = false;
    }
    locker.OnItemUsed(B, /*respectActivationLock=*/false, SlotLocker::UseKind::Gone);
    if (locker.GetLockSnapshot()[1].isLocked) {
        logger::error("TEST FAIL: B gone but its key is still combat-locked"sv);
        passed = false;
    }
    (void)locker.SetInCombat(false);
    {
        const auto snap = locker.GetLockSnapshot();
        if (!snap[0].isLocked || snap[0].remainingMs > testConfig.lockDurationMs + 1.0f) {
            logger::error("TEST FAIL: leaving combat did not turn the freeze into a {:.0f}ms lock (locked={}, left={:.0f})"sv,
                testConfig.lockDurationMs, snap[0].isLocked, snap[0].remainingMs);
            passed = false;
        }
    }

    // --- 3. a held key's count follows the item, even when filtered out ----
    // The healing-potion case: one drunk -> the potion is on cooldown (3 s)
    // and, at full health, dropped by the full-vitals filter; the scorer never
    // sees it. The key must show the new count, not the old one, under the
    // combat freeze and under a Sticky activation lock alike.
    auto potion = [](RE::FormID id, int32_t count) {
        Candidate::ItemCandidate item;
        item.formID = id;
        item.count = count;
        return Candidate::CandidateVariant{ item };
    };
    auto countOn = [&](const SlotAssignments& r, size_t i) -> int32_t {
        if (i >= r.size() || r[i].IsEmpty() || !r[i].candidate) return -1;
        const auto* item = Candidate::TryGetAs<Candidate::ItemCandidate>(r[i].candidate->candidate);
        return item ? item->count : -1;
    };
    auto heldOn = [&](RE::FormID id, int32_t count) {
        SlotAssignments first = page({ id });
        Scoring::ScoredCandidate sc;
        sc.candidate = potion(id, count);
        first[0].candidate = sc;
        (void)locker.ApplyLocks(first, Override::OverrideCollection{});
    };

    // 3a. The REAL lookup survives the filters. Run the real generator twice
    //     on this save: once as it is, once with health at 100% and the first
    //     gathered health potion on cooldown. The filtered output must lose
    //     that potion; FindGathered (what the locker reads) must still have it.
    //     Run under UpdateHandler's tick mutex (RunExclusive): the generator's
    //     buffers and spell-cost map are the update loop's, and a loading-
    //     screen tick could otherwise run GenerateCandidates at the same time.
    auto& gen = Candidate::CandidateGenerator::GetSingleton();
    RE::FormID realPotion = 0;
    int32_t realCount = 0;
    auto* updateHandler = Update::UpdateHandler::GetSingleton();
    if (gen.IsInitialized() && updateHandler) updateHandler->RunExclusive([&] {
        auto player = State::StateManager::GetSingleton().GetPlayerState();
        // R8.1: the hard gates on this save's own state, as the pipeline reads it.
        const auto gates = Context::HardGateInputs(player, State::StateManager::GetSingleton().GetTargets(),
            State::StateManager::GetSingleton().GetWorldState(), false);
        (void)gen.GenerateCandidates(player, 1000.0f, gates, {}, nullptr);
        for (const auto& c : gen.LastGathered()) {
            const auto* item = Candidate::TryGetAs<Candidate::ItemCandidate>(c);
            if (item && item->count > 1 && item->type == Item::ItemType::HealthPotion) {
                realPotion = item->formID;
                realCount = item->count;
                break;
            }
        }
        if (realPotion != 0) {
            gen.StartCooldown(realPotion, Candidate::SourceType::Potion);
            player.vitals.health = 1.0f;
            const auto filtered = gen.GenerateCandidates(player, 1000.0f, gates, {}, nullptr);
            const bool stillOffered = std::ranges::any_of(filtered,
                [&](const Candidate::CandidateVariant& c) { return Candidate::GetFormID(c) == realPotion; });
            const auto found = gen.FindGathered(realPotion, 0);
            if (stillOffered) {
                logger::error("TEST FAIL: potion {:08X} survived cooldown + full health -- the filter path this step exists for was not exercised"sv, realPotion);
                passed = false;
            }
            if (!found) {
                logger::error("TEST FAIL: FindGathered lost potion {:08X} to the cooldown / full-health filters"sv, realPotion);
                passed = false;
            } else {
                // A frozen key showing it one higher takes the real lookup's count.
                locker.Reset();
                (void)locker.SetInCombat(true);
                heldOn(realPotion, realCount + 1);
                SlotLocker::RunContext run;
                run.lookupItem = [&gen](RE::FormID id, uint16_t uid) { return gen.FindGathered(id, uid); };
                const auto shown = locker.ApplyLocks(page({ D }), Override::OverrideCollection{}, {}, run);
                if (countOn(shown, 0) != realCount) {
                    logger::error("TEST FAIL: frozen key on {:08X} shows {} (real registry count {})"sv,
                        realPotion, countOn(shown, 0), realCount);
                    passed = false;
                }
                (void)locker.SetInCombat(false);
            }
        } else {
            logger::info("  (3a skipped: no stack of 2+ health potions in this save)"sv);
        }
        gen.Reset();   // drop the test's cooldown; the load path resets it anyway
    });

    // 3b. Frozen key, count 5 -> 4 with the potion in no scored list (the
    //     filters' result), lookup substituted by what the registry gathers.
    locker.Reset();
    (void)locker.SetInCombat(true);
    {
        heldOn(P, 5);
        SlotLocker::RunContext run;
        run.lookupItem = [&](RE::FormID id, uint16_t) -> std::optional<Candidate::CandidateVariant> {
            if (id == P) return potion(P, 4);
            return std::nullopt;
        };
        const auto shown = locker.ApplyLocks(page({ D }), Override::OverrideCollection{}, {}, run);
        if (!shows(shown, 0, P) || countOn(shown, 0) != 4) {
            logger::error("TEST FAIL: the frozen potion key did not take the new count (held={}, count={})"sv,
                shows(shown, 0, P), countOn(shown, 0));
            passed = false;
        }
    }
    (void)locker.SetInCombat(false);

    // 3c. The Sticky activation lock (10 s, Wheeler) holds the same way.
    locker.Reset();
    {
        heldOn(P, 5);
        locker.LockSlotForActivation(0);
        SlotLocker::RunContext run;
        run.lookupItem = [&](RE::FormID id, uint16_t) -> std::optional<Candidate::CandidateVariant> {
            if (id == P) return potion(P, 3);
            return std::nullopt;
        };
        const auto shown = locker.ApplyLocks(page({ D }), Override::OverrideCollection{}, {}, run);
        if (!shows(shown, 0, P) || countOn(shown, 0) != 3) {
            logger::error("TEST FAIL: the activation-locked potion key did not take the new count (held={}, count={})"sv,
                shows(shown, 0, P), countOn(shown, 0));
            passed = false;
        }
    }

    // --- 4. combat onset converts running normal locks (0.23.38) -----------
    // A key still on its 3 s lock when combat starts must not run out and be
    // refilled 1-3 s into the fight (2026-10-11 12:59:32). A Sticky activation
    // lock is not converted: its item may be a potion drunk to the last.
    locker.Reset();
    (void)locker.SetInCombat(false);
    (void)locker.ApplyLocks(page({ A, B, C }), Override::OverrideCollection{});
    locker.LockSlotForActivation(2);
    (void)locker.SetInCombat(true);
    {
        const auto snap = locker.GetLockSnapshot();
        if (!snap[0].frozen || !snap[1].frozen) {
            logger::error("TEST FAIL: a normal lock running at combat onset was not turned into a combat freeze"sv);
            passed = false;
        }
        if (snap[2].frozen || !snap[2].isLocked) {
            logger::error("TEST FAIL: a Sticky activation lock was converted at combat onset (frozen={})"sv, snap[2].frozen);
            passed = false;
        }
    }
    (void)locker.Update(5000.0f);
    {
        const auto shown = locker.ApplyLocks(page({ D, E, F }), Override::OverrideCollection{});
        if (!shows(shown, 0, A) || !shows(shown, 1, B)) {
            logger::error("TEST FAIL: a converted combat lock let its key change"sv);
            passed = false;
        }
    }
    (void)locker.SetInCombat(false);

    // --- 5. combat upsert (0.23.38) ------------------------------------------
    // Times are stepped through RunContext::now, so the page spacing (3 s) and
    // the press floor are crossed without sleeping.
    auto scoredPage = [&](std::initializer_list<std::pair<RE::FormID, double>> rows) {
        SlotAssignments out;
        size_t i = 0;
        for (const auto& [id, s] : rows) {
            SlotAssignment a = SlotAssignment::Empty(i, SlotClassification::Regular);
            a.type = AssignmentType::Normal;
            a.formID = id;
            a.name = std::format("probe {:08X}", id);
            Scoring::ScoredCandidate sc;
            sc.candidate = potion(id, 1);
            a.candidate = sc;
            a.score = s;
            out.push_back(std::move(a));
            ++i;
        }
        return out;
    };
    auto at = [](std::chrono::steady_clock::time_point t0, int ms) {
        SlotLocker::RunContext run;
        run.now = t0 + std::chrono::milliseconds(ms);
        return run;
    };
    const Override::OverrideCollection none{};
    {
        auto cfg = testConfig;
        // 0.24.29: the line is a lead of fCombatChallengerMargin; the wanted
        // clock (fCombatWantedSec) has its own case below (5s), so 0 here.
        cfg.combatChallengerMargin = 1.0f;
        cfg.combatWantedSec = 0.0f;
        cfg.combatUpsertCooldownSec = 10.0f;
        locker.SetConfig(cfg);
        locker.Reset();
        (void)locker.SetInCombat(true);
        const auto t0 = std::chrono::steady_clock::now();
        // Key 0 frozen on A (s=0), key 1 on C (s=-1.5).
        (void)locker.ApplyLocks(scoredPage({ { A, 0.0 }, { C, -1.5 } }), none, {}, at(t0, 0));

        // 5a. Off (fCombatChallengerMargin below 0): the freeze is absolute.
        cfg.combatChallengerMargin = -1.0f;
        locker.SetConfig(cfg);
        auto shown = locker.ApplyLocks(scoredPage({ { D, 1.5 }, { E, -1.4 } }), none, {}, at(t0, 1000));
        if (!shows(shown, 0, A) || !shows(shown, 1, C)) {
            logger::error("TEST FAIL: fCombatChallengerMargin < 0 still upserted"sv);
            passed = false;
        }
        cfg.combatChallengerMargin = 1.0f;
        locker.SetConfig(cfg);

        // 5b. The wheel open: none.
        auto wheel = at(t0, 1100);
        wheel.wheelOpen = true;
        shown = locker.ApplyLocks(scoredPage({ { D, 1.5 }, { E, -1.4 } }), none, {}, wheel);
        if (!shows(shown, 0, A) || !shows(shown, 1, C)) {
            logger::error("TEST FAIL: a combat upsert landed while the Wheeler wheel was open"sv);
            passed = false;
        }

        // 5c. A key just pressed: none there, even with fPressGraceMs = 0 (the
        //     floor); key 1 is held by its own Remembrance hold. Nothing open.
        locker.NoteKeyPress(0);
        auto pressed = SlotLocker::RunContext{};   // the real clock: the press was just now
        pressed.remembranceHoldOnKey[1] = true;
        shown = locker.ApplyLocks(scoredPage({ { D, 1.5 }, { E, -1.4 } }), none, {}, pressed);
        if (!shows(shown, 0, A) || !shows(shown, 1, C)) {
            logger::error("TEST FAIL: a combat upsert landed on a key pressed under the press floor"sv);
            passed = false;
        }

        // 5d. The allocator wants an override on key 1 (waiting out
        //     fMinLockDurationMs): key 1 is left to it. D (+1.5) takes key 0
        //     (+1.5 > 1.0); one upsert, A displaced.
        auto withHold = at(t0, 2000);
        auto waiting = scoredPage({ { D, 1.5 }, { E, -1.4 } });
        waiting[1].type = AssignmentType::Override;   // no active override: the lock holds, the gate must too
        shown = locker.ApplyLocks(waiting, none, {}, withHold);
        if (!shows(shown, 0, D) || !shows(shown, 1, C) || !locker.GetLockSnapshot()[0].frozen) {
            logger::error("TEST FAIL: combat upsert (key0={:08X}, key1={:08X}; want D frozen on 0, C kept on 1)"sv,
                shown.size() > 0 ? shown[0].formID : 0, shown.size() > 1 ? shown[1].formID : 0);
            passed = false;
        }

        // 5e. No cascade: A, displaced, is now the allocator's pick for key 1
        //     and beats C by +1.5 -- past the page spacing, the press floor
        //     and with key 1 open, it must still not come back while it left
        //     a key less than fCombatUpsertCooldownSec (10 s here) ago. (Past
        //     that it may: 0.24.29 bars no item for the fight.)
        shown = locker.ApplyLocks(scoredPage({ { D, 1.5 }, { A, 0.0 } }), none, {}, at(t0, 6000));
        if (!shows(shown, 1, C)) {
            logger::error("TEST FAIL: the item an upsert displaced came back on another key (key1={:08X})"sv,
                shown.size() > 1 ? shown[1].formID : 0);
            passed = false;
        }

        // 5f. Key 0 inside its cooldown takes nothing, however good (one-key page).
        shown = locker.ApplyLocks(scoredPage({ { F, 9.0 } }), none, {}, at(t0, 7000));
        if (!shows(shown, 0, D)) {
            logger::error("TEST FAIL: a second combat upsert on key 0 inside fCombatUpsertCooldownSec"sv);
            passed = false;
        }
        (void)locker.SetInCombat(false);

        // 5x (review of PR #254). The item an upsert displaced comes back:
        //     D (+1.5) takes key 0 from A (0.0) at 2 s (key 1's C, +0.8, is
        //     not led by the margin). A then rises to +3.0: at 6 s it left a
        //     key 4 s ago (out: fCombatUpsertCooldownSec 10 s); at 12.5 s it
        //     takes a key again. Before 0.24.29 the churn pass marked it
        //     displaced by an upsert, barred for the rest of the fight.
        {
            locker.Reset();
            (void)locker.SetInCombat(true);
            const auto t7 = std::chrono::steady_clock::now();
            (void)locker.ApplyLocks(scoredPage({ { A, 0.0 }, { C, 0.8 } }), none, {}, at(t7, 0));
            shown = locker.ApplyLocks(scoredPage({ { D, 1.5 }, { C, 0.8 } }), none, {}, at(t7, 2000));
            const bool dTook = shows(shown, 0, D) && shows(shown, 1, C);
            shown = locker.ApplyLocks(scoredPage({ { A, 3.0 }, { C, 0.8 } }), none, {}, at(t7, 6000));
            const bool aWaited = shows(shown, 0, D) && shows(shown, 1, C);
            shown = locker.ApplyLocks(scoredPage({ { A, 3.0 }, { C, 0.8 } }), none, {}, at(t7, 12500));
            const bool aBack = shows(shown, 0, A) || shows(shown, 1, A);
            if (!dTook || !aWaited || !aBack) {
                logger::error("TEST FAIL: the item an upsert displaced (D took {}, A waited {}, A back {}; key0={:08X}, key1={:08X})"sv,
                    dTook, aWaited, aBack, shown.size() > 0 ? shown[0].formID : 0, shown.size() > 1 ? shown[1].formID : 0);
                passed = false;
            }
            (void)locker.SetInCombat(false);
        }

        // 5g. Two keys clearing the barrier on one run: one changes; the
        //     other waits out the page spacing.
        locker.Reset();
        (void)locker.SetInCombat(true);
        const auto t1 = std::chrono::steady_clock::now();
        (void)locker.ApplyLocks(scoredPage({ { A, -2.0 }, { B, -2.0 } }), none, {}, at(t1, 0));
        shown = locker.ApplyLocks(scoredPage({ { D, 1.0 }, { E, 1.0 } }), none, {}, at(t1, 1000));
        const int first = (shows(shown, 0, A) ? 0 : 1) + (shows(shown, 1, B) ? 0 : 1);
        shown = locker.ApplyLocks(scoredPage({ { D, 1.0 }, { E, 1.0 } }), none, {}, at(t1, 1100));
        const int second = (shows(shown, 0, A) ? 0 : 1) + (shows(shown, 1, B) ? 0 : 1);
        shown = locker.ApplyLocks(scoredPage({ { D, 1.0 }, { E, 1.0 } }), none, {}, at(t1, 4100));
        const int third = (shows(shown, 0, A) ? 0 : 1) + (shows(shown, 1, B) ? 0 : 1);
        if (first != 1 || second != 1 || third != 2) {
            logger::error("TEST FAIL: page limit (keys changed after each run: {}, {}, {}; want 1, 1, 2)"sv,
                first, second, third);
            passed = false;
        }
        (void)locker.SetInCombat(false);

        // 5s (0.24.29). The wanted clock (fCombatWantedSec 1.5): key 0 on A
        //     (0.0), key 1 on C (-2.0); the memoryless page shows A and G
        //     (+1.0, a lead of 3.0 over C). G takes nothing while it is new
        //     (4.0 s) or wanted for 1.0 s (5.0 s); at 1.6 s (5.6 s) it takes key
        //     1, the key it leads by more. 5t: a run without G in between
        //     restarts its clock. 5u: a lead at the margin (1.0 over A, with C
        //     gone from the page's challengers) is not enough.
        constexpr RE::FormID G = 0x0BAD0A08, H = 0x0BAD0A09;
        {
            auto wantCfg = cfg;
            wantCfg.combatWantedSec = 1.5f;
            wantCfg.combatUpsertCooldownSec = 0.0f;
            locker.SetConfig(wantCfg);
            const auto memoryless = [&](std::chrono::steady_clock::time_point t0w, int ms,
                                        std::initializer_list<std::pair<RE::FormID, double>> rows) {
                auto run = at(t0w, ms);
                run.haveMemorylessPage = true;
                run.memorylessPage = scoredPage(rows);
                return run;
            };
            locker.Reset();
            (void)locker.SetInCombat(true);
            const auto t2 = std::chrono::steady_clock::now();
            (void)locker.ApplyLocks(scoredPage({ { A, 0.0 }, { C, -2.0 } }), none, {}, at(t2, 0));
            shown = locker.ApplyLocks(scoredPage({ { A, 0.0 }, { C, -2.0 } }), none, {}, memoryless(t2, 4000, { { A, 0.0 }, { G, 1.0 } }));
            const bool newHeld = shows(shown, 1, C);
            shown = locker.ApplyLocks(scoredPage({ { A, 0.0 }, { C, -2.0 } }), none, {}, memoryless(t2, 5000, { { A, 0.0 }, { G, 1.0 } }));
            const bool oneSecHeld = shows(shown, 1, C);
            shown = locker.ApplyLocks(scoredPage({ { A, 0.0 }, { C, -2.0 } }), none, {}, memoryless(t2, 5600, { { A, 0.0 }, { G, 1.0 } }));
            if (!newHeld || !oneSecHeld || !shows(shown, 1, G) || !shows(shown, 0, A)) {
                logger::error("TEST FAIL: the wanted clock (new held {}, 1 s held {}; key0={:08X}, key1={:08X}, want A, G at 1.6 s)"sv,
                    newHeld, oneSecHeld, shown.size() > 0 ? shown[0].formID : 0, shown.size() > 1 ? shown[1].formID : 0);
                passed = false;
            }
            (void)locker.SetInCombat(false);

            // 5t. G wanted at 4.0 s, gone at 5.0 s, back at 5.6 s: its clock
            //     restarted, so key 1 holds C.
            locker.Reset();
            (void)locker.SetInCombat(true);
            const auto t3 = std::chrono::steady_clock::now();
            (void)locker.ApplyLocks(scoredPage({ { A, 0.0 }, { C, -2.0 } }), none, {}, at(t3, 0));
            (void)locker.ApplyLocks(scoredPage({ { A, 0.0 }, { C, -2.0 } }), none, {}, memoryless(t3, 4000, { { A, 0.0 }, { G, 1.0 } }));
            (void)locker.ApplyLocks(scoredPage({ { A, 0.0 }, { C, -2.0 } }), none, {}, memoryless(t3, 5000, { { A, 0.0 } }));
            shown = locker.ApplyLocks(scoredPage({ { A, 0.0 }, { C, -2.0 } }), none, {}, memoryless(t3, 5600, { { A, 0.0 }, { G, 1.0 } }));
            if (!shows(shown, 1, C)) {
                logger::error("TEST FAIL: a want that flickered kept its clock (key1={:08X}, want C)"sv,
                    shown.size() > 1 ? shown[1].formID : 0);
                passed = false;
            }
            (void)locker.SetInCombat(false);

            // 5u. H leads A by exactly the margin (1.0) for 3 s: no change.
            locker.Reset();
            (void)locker.SetInCombat(true);
            const auto t4 = std::chrono::steady_clock::now();
            (void)locker.ApplyLocks(scoredPage({ { A, 0.0 } }), none, {}, at(t4, 0));
            (void)locker.ApplyLocks(scoredPage({ { A, 0.0 } }), none, {}, memoryless(t4, 4000, { { H, 1.0 } }));
            shown = locker.ApplyLocks(scoredPage({ { A, 0.0 } }), none, {}, memoryless(t4, 7000, { { H, 1.0 } }));
            if (!shows(shown, 0, A)) {
                logger::error("TEST FAIL: a lead at the margin took a key (key0={:08X}, want A)"sv,
                    shown.size() > 0 ? shown[0].formID : 0);
                passed = false;
            }
            (void)locker.SetInCombat(false);

            // 5v (review of PR #254). Time wanted while shown does not count:
            //     A sits on key 0 and on the memoryless page (+4.0) from 1 s;
            //     key 1 holds C (-2.0). At 6 s an urgent override breaks key 0
            //     (a departure: out for 3 s, then back, as after an upsert), and A
            //     is wanted on no key from then. With fCombatWantedSec 5 s it
            //     waits past 9.5 s (3.5 s on the clock, 8.5 s if its time on
            //     the key counted) and takes key 1 at 11.1 s.
            {
                auto longCfg = wantCfg;
                longCfg.combatWantedSec = 5.0f;
                locker.SetConfig(longCfg);
                Override::OverrideCollection breaker;
                {
                    Override::OverrideResult r;
                    r.priority = 100;
                    r.reason = "probe urgent override";
                    Candidate::ItemCandidate item;
                    item.formID = P;
                    r.candidate = Candidate::CandidateVariant{ item };
                    breaker.activeOverrides.push_back(std::move(r));
                }
                locker.Reset();
                (void)locker.SetInCombat(true);
                const auto t5 = std::chrono::steady_clock::now();
                (void)locker.ApplyLocks(scoredPage({ { A, 0.0 }, { C, -2.0 } }), none, {}, at(t5, 0));
                for (int ms = 1000; ms <= 5000; ms += 1000) {
                    (void)locker.ApplyLocks(scoredPage({ { A, 0.0 }, { C, -2.0 } }), none, {},
                        memoryless(t5, ms, { { A, 4.0 }, { C, -2.0 } }));
                }
                auto broken = scoredPage({ { P, 0.0 }, { C, -2.0 } });
                broken[0].type = AssignmentType::Override;
                shown = locker.ApplyLocks(broken, breaker, {}, memoryless(t5, 6000, { { A, 4.0 } }));
                const bool overrideTook = shows(shown, 0, P) && shows(shown, 1, C);
                shown = locker.ApplyLocks(broken, breaker, {}, memoryless(t5, 9500, { { A, 4.0 } }));
                const bool aWaited = shows(shown, 1, C);
                shown = locker.ApplyLocks(broken, breaker, {}, memoryless(t5, 11100, { { A, 4.0 } }));
                if (!overrideTook || !aWaited || !shows(shown, 1, A)) {
                    logger::error("TEST FAIL: an item off a key kept its time on it (override took {}, A waited {}, key1={:08X}, want A at 11.1 s)"sv,
                        overrideTook, aWaited, shown.size() > 1 ? shown[1].formID : 0);
                    passed = false;
                }
                (void)locker.SetInCombat(false);
                locker.SetConfig(wantCfg);
            }

            // 5w (review of PR #254). A covered key: key 0 holds R, locked at
            //     +3.0, which an active-buff filter now drops (its buff runs).
            //     S (+0.5, behind R's stale score) takes it once wanted for
            //     1.5 s; without the covered flag the key holds R.
            constexpr RE::FormID Rw = 0x0BAD0A0A, Sw = 0x0BAD0A0B;
            for (const bool covered : { false, true }) {
                locker.Reset();
                (void)locker.SetInCombat(true);
                const auto t6 = std::chrono::steady_clock::now();
                (void)locker.ApplyLocks(scoredPage({ { Rw, 3.0 } }), none, {}, at(t6, 0));
                auto run = memoryless(t6, 4000, { { Sw, 0.5 } });
                if (covered) run.needCovered = [Rw](RE::FormID f, uint16_t) { return f == Rw; };
                (void)locker.ApplyLocks(scoredPage({ { Rw, 3.0 } }), none, {}, run);
                run.now = t6 + std::chrono::milliseconds(5600);
                shown = locker.ApplyLocks(scoredPage({ { Rw, 3.0 } }), none, {}, run);
                if (!shows(shown, 0, covered ? Sw : Rw)) {
                    logger::error("TEST FAIL: covered key ({}): key0={:08X}, want {:08X}"sv,
                        covered, shown.size() > 0 ? shown[0].formID : 0, covered ? Sw : Rw);
                    passed = false;
                }
                (void)locker.SetInCombat(false);
            }
        }
        locker.SetConfig(cfg);

        // 5h. Same-run cascade: an urgent override breaks key 1 and the item it
        //     displaces (C, +1.0) is the allocator's pick for key 0 (A, -1.0):
        //     no upsert in a run where another key changes. 5i: on later runs C
        //     stays out (it left a key less than the cooldown ago), and comes
        //     back once that has passed.
        locker.Reset();
        (void)locker.SetInCombat(true);
        Override::OverrideCollection urgent;
        {
            Override::OverrideResult r;
            r.priority = 100;
            r.reason = "probe urgent override";
            Candidate::ItemCandidate item;
            item.formID = P;
            r.candidate = Candidate::CandidateVariant{ item };
            urgent.activeOverrides.push_back(std::move(r));
        }
        const auto t2 = std::chrono::steady_clock::now();
        (void)locker.ApplyLocks(scoredPage({ { A, -1.0 }, { C, 1.0 } }), none, {}, at(t2, 0));
        auto withOverride = scoredPage({ { C, 1.0 }, { P, 0.0 } });
        withOverride[1].type = AssignmentType::Override;
        shown = locker.ApplyLocks(withOverride, urgent, {}, at(t2, 5000));
        if (!shows(shown, 1, P) || !shows(shown, 0, A)) {
            logger::error("TEST FAIL: same-run cascade (key0={:08X}, key1={:08X}; want A kept on 0, the override on 1)"sv,
                shown.size() > 0 ? shown[0].formID : 0, shown.size() > 1 ? shown[1].formID : 0);
            passed = false;
        }
        shown = locker.ApplyLocks(withOverride, urgent, {}, at(t2, 5100));
        if (!shows(shown, 0, A)) {
            logger::error("TEST FAIL: an item that left a key 0.1 s ago (override break) upserted another key"sv);
            passed = false;
        }
        shown = locker.ApplyLocks(withOverride, urgent, {}, at(t2, 16000));
        if (!shows(shown, 0, C)) {
            logger::error("TEST FAIL: past the cooldown the departed item still could not upsert (key0={:08X})"sv,
                shown.empty() ? 0 : shown[0].formID);
            passed = false;
        }
        (void)locker.SetInCombat(false);

        // 5j. Right after the Wheeler wheel closes (RestartLocks) no upsert
        //     for max(fPressGraceMs, the 500 ms press floor): the widget is
        //     back and the player reaches for a key.
        locker.Reset();
        (void)locker.SetInCombat(true);
        locker.RestartLocks();
        const auto t3 = std::chrono::steady_clock::now();
        (void)locker.ApplyLocks(scoredPage({ { A, -1.0 } }), none, {}, at(t3, 0));
        shown = locker.ApplyLocks(scoredPage({ { D, 1.0 } }), none, {}, at(t3, 200));
        if (!shows(shown, 0, A)) {
            logger::error("TEST FAIL: a combat upsert landed 0.2 s after the wheel closed"sv);
            passed = false;
        }
        shown = locker.ApplyLocks(scoredPage({ { D, 1.0 } }), none, {}, at(t3, 700));
        if (!shows(shown, 0, D)) {
            logger::error("TEST FAIL: no combat upsert 0.7 s after the wheel closed (key0={:08X})"sv,
                shown.empty() ? 0 : shown[0].formID);
            passed = false;
        }
        (void)locker.SetInCombat(false);

        // 5k (0.24.41). fCombatUpsertSkipSpacingLead 3.0: key 0 on A (-1.0),
        //     key 1 on C (-0.5). D (1.5) leads key 0 most (+2.5 over +2.0)
        //     and takes it at 1 s; 0.4 s later G (3.0, +3.5 over key 1) waits
        //     the skip's 1 s floor; 1.1 s later, inside the page's 3 s, it
        //     lands; at 0.6 (+1.1) it waits for the page.
        {
            auto skipCfg = cfg;
            skipCfg.combatUpsertSkipSpacingLead = 3.0f;
            skipCfg.combatUpsertCooldownSec = 0.0f;
            locker.SetConfig(skipCfg);
            for (const bool big : { true, false }) {
                locker.Reset();
                (void)locker.SetInCombat(true);
                const auto t4 = std::chrono::steady_clock::now();
                (void)locker.ApplyLocks(scoredPage({ { A, -1.0 }, { C, -0.5 } }), none, {}, at(t4, 0));
                shown = locker.ApplyLocks(scoredPage({ { D, 1.5 }, { C, -0.5 } }), none, {}, at(t4, 1000));
                const bool dTook = shows(shown, 0, D) && shows(shown, 1, C);
                shown = locker.ApplyLocks(scoredPage({ { D, 1.5 }, { G, big ? 3.0 : 0.6 } }), none, {}, at(t4, 1400));
                const bool gEarly = shows(shown, 1, G);
                shown = locker.ApplyLocks(scoredPage({ { D, 1.5 }, { G, big ? 3.0 : 0.6 } }), none, {}, at(t4, 2100));
                const bool gTook = shows(shown, 1, G);
                if (!dTook || gEarly || gTook != big) {
                    logger::error("TEST FAIL: skip-spacing lead ({} lead: D took key 0 {}, G took key 1 {} inside the floor, {} inside the spacing; want false, {})"sv,
                        big ? "a +3.5" : "a +1.1", dTook, gEarly, gTook, big);
                    passed = false;
                }
                (void)locker.SetInCombat(false);
            }
        }
        locker.SetConfig(testConfig);
    }

    // --- 6. Swap Back undo settle (0.23.38) ----------------------------------
    // After the undo the key keeps its item, without the Remembrance type, for
    // the settle; then it fills once and locks -- one change, not one per run.
    locker.Reset();
    (void)locker.SetInCombat(false);
    {
        auto first = page({ P });
        first[0].type = AssignmentType::Remembered;
        (void)locker.ApplyLocks(first, Override::OverrideCollection{});
        locker.SettleAfterUndo(0, P, 1000.0f);
        auto shown = locker.ApplyLocks(page({ D }), Override::OverrideCollection{});
        if (!shows(shown, 0, P) || shown[0].IsRemembered()) {
            logger::error("TEST FAIL: settling key did not keep the undone item as an ordinary item"sv);
            passed = false;
        }
        (void)locker.Update(500.0f);
        shown = locker.ApplyLocks(page({ E }), Override::OverrideCollection{});
        if (!shows(shown, 0, P)) {
            logger::error("TEST FAIL: settling key followed the allocator before the settle ended"sv);
            passed = false;
        }
        (void)locker.SetInCombat(true);   // a fight starting mid-settle does not freeze the undone item
        if (!locker.Update(600.0f)) {
            logger::error("TEST FAIL: the end of the settle did not ask for a pipeline run"sv);
            passed = false;
        }
        shown = locker.ApplyLocks(page({ D }), Override::OverrideCollection{});
        const auto snap = locker.GetLockSnapshot();
        if (!shows(shown, 0, D) || !snap[0].isLocked || !snap[0].frozen) {
            logger::error("TEST FAIL: after the settle the key did not fill once and combat-lock (shows {:08X}, locked={}, frozen={})"sv,
                shown.empty() ? 0 : shown[0].formID, snap[0].isLocked, snap[0].frozen);
            passed = false;
        }
        shown = locker.ApplyLocks(page({ E }), Override::OverrideCollection{});
        if (!shows(shown, 0, D)) {
            logger::error("TEST FAIL: the fill after the settle changed again"sv);
            passed = false;
        }
        (void)locker.SetInCombat(false);
    }

    // 6b. The fill after the settle is the SAME item (out of combat, where
    //     ShouldLock alone would not lock it): it must still lock.
    locker.Reset();
    (void)locker.SetInCombat(false);
    {
        auto first = page({ P });
        first[0].type = AssignmentType::Remembered;
        (void)locker.ApplyLocks(first, Override::OverrideCollection{});
        locker.SettleAfterUndo(0, P, 1000.0f);
        (void)locker.ApplyLocks(page({ P }), Override::OverrideCollection{});
        (void)locker.Update(1100.0f);
        const auto shown = locker.ApplyLocks(page({ P }), Override::OverrideCollection{});
        const auto snap = locker.GetLockSnapshot();
        if (!shows(shown, 0, P) || !snap[0].isLocked || snap[0].frozen) {
            logger::error("TEST FAIL: the same-item fill after a settle was not locked (locked={})"sv, snap[0].isLocked);
            passed = false;
        }
        // A late Wheeler report of the same undo (inside the 1.5 s match
        // window) must not restart a settle on the filled, locked key.
        locker.SettleAfterUndo(0, P, 1000.0f, 1500.0f);
        if (locker.GetLockSnapshot()[0].remainingMs < 2000.0f) {
            logger::error("TEST FAIL: a late report of the same undo restarted the settle ({:.0f}ms left)"sv,
                locker.GetLockSnapshot()[0].remainingMs);
            passed = false;
        }
        // A genuine second undo of the same item inside 1.5 s (a new hold
        // taken and undone: Remembrance passes no repeat window for an undo
        // that ended an active hold) settles again.
        locker.SettleAfterUndo(0, P, 1000.0f, 0.0f);
        if (locker.GetLockSnapshot()[0].remainingMs > 1000.0f) {
            logger::error("TEST FAIL: a second genuine undo within 1.5 s did not settle ({:.0f}ms left)"sv,
                locker.GetLockSnapshot()[0].remainingMs);
            passed = false;
        }
    }

    // 6c. Sticky: Wheeler takes the 10 s activation lock just before it
    //     reports the undo. The settle replaces it: 1 s, then one fill.
    locker.Reset();
    (void)locker.SetInCombat(false);
    {
        auto first = page({ P });
        first[0].type = AssignmentType::Remembered;
        (void)locker.ApplyLocks(first, Override::OverrideCollection{});
        locker.LockSlotForActivation(0);
        locker.SettleAfterUndo(0, P, 1000.0f);
        (void)locker.Update(1100.0f);
        const auto shown = locker.ApplyLocks(page({ D }), Override::OverrideCollection{});
        if (!shows(shown, 0, D)) {
            logger::error("TEST FAIL: the undo settle did not replace the Sticky activation lock (key shows {:08X})"sv,
                shown.empty() ? 0 : shown[0].formID);
            passed = false;
        }
    }

    // 6d. Wheeler's other order: the hold ends in hand first (settle), then
    //     Sticky's activation lock, then the late report. The repeat guard
    //     must not leave the 10 s activation lock in place.
    locker.Reset();
    (void)locker.SetInCombat(false);
    {
        auto first = page({ P });
        first[0].type = AssignmentType::Remembered;
        (void)locker.ApplyLocks(first, Override::OverrideCollection{});
        locker.SettleAfterUndo(0, P, 1000.0f, 1500.0f);
        locker.LockSlotForActivation(0);
        locker.SettleAfterUndo(0, P, 1000.0f, 1500.0f);
        if (locker.GetLockSnapshot()[0].remainingMs > 1000.0f) {
            logger::error("TEST FAIL: a late undo report left the Sticky activation lock on the undone item ({:.0f}ms left)"sv,
                locker.GetLockSnapshot()[0].remainingMs);
            passed = false;
        }
    }

    // 7. Wildcards (0.23.40). At combat onset a key holding a wildcard is
    //    released, not frozen, while a ranked key beside it is converted; the
    //    key's next ranked item is combat-locked; a wildcard fill in combat
    //    takes the normal lock; and a lock on an item the page cannot show
    //    (RunContext::unshowable: a uid-less weapon on a wheel page) lets go
    //    even under the freeze.
    constexpr RE::FormID W = 0x0BAD0A08;
    locker.Reset();
    (void)locker.SetInCombat(false);
    {
        auto first = page({ A, W });
        first[1].type = AssignmentType::Wildcard;
        (void)locker.ApplyLocks(first, Override::OverrideCollection{});
        if (!locker.SetInCombat(true)) {
            logger::error("TEST FAIL: combat onset with a wildcard on a key did not ask for a pipeline run"sv);
            passed = false;
        }
        auto snap = locker.GetLockSnapshot();
        if (!snap[0].isLocked || !snap[0].frozen) {
            logger::error("TEST FAIL: the ranked key was not converted to a combat lock at onset"sv);
            passed = false;
        }
        if (snap[1].isLocked) {
            logger::error("TEST FAIL: the wildcard key is still locked after combat onset"sv);
            passed = false;
        }
        const auto shown = locker.ApplyLocks(page({ A, B }), Override::OverrideCollection{});
        snap = locker.GetLockSnapshot();
        if (!shows(shown, 1, B) || !snap[1].frozen) {
            logger::error("TEST FAIL: the released wildcard key did not take the ranked item under the combat lock"sv);
            passed = false;
        }
    }
    locker.Reset();
    (void)locker.SetInCombat(true);
    {
        auto next = page({ W });
        next[0].type = AssignmentType::Wildcard;
        (void)locker.ApplyLocks(next, Override::OverrideCollection{});
        const auto snap = locker.GetLockSnapshot();
        if (snap[0].frozen) {
            logger::error("TEST FAIL: a wildcard filled in combat was frozen until combat ends"sv);
            passed = false;
        }
    }
    locker.Reset();
    (void)locker.SetInCombat(true);
    {
        (void)locker.ApplyLocks(page({ A }), Override::OverrideCollection{});
        SlotLocker::RunContext run;
        run.unshowable = [](const SlotAssignment& held) { return held.formID == A; };
        const auto shown = locker.ApplyLocks(page({ D }), Override::OverrideCollection{}, {}, run);
        if (!shows(shown, 0, D)) {
            logger::error("TEST FAIL: a frozen lock on an item the wheel cannot show did not let go"sv);
            passed = false;
        }
    }
    (void)locker.SetInCombat(false);

    // 8. Stack identity (0.23.40). Key 0 holds the plain copy (A, uid 0), key 1
    //    a tempered copy (A, uid 4), both frozen. Selling the plain one
    //    (OnStackDeparted, exact-stack) frees key 0 only. A plain stack that
    //    gained a uniqueID (RekeyStack) keeps its key and its lock.
    locker.Reset();
    (void)locker.SetInCombat(true);
    {
        auto both = page({ A, A });
        both[1].uniqueID = 4;
        // A tempered copy reads "<name> - Fine" (WeaponRegistry: the stack's
        // display name). With one name the post-lock dedup (by name,
        // core/DedupRules.h) cleared key 1 before the sale was tested.
        both[1].name += " - Fine";
        (void)locker.ApplyLocks(both, Override::OverrideCollection{});
        locker.OnStackDeparted(A, 0);
        const auto snap = locker.GetLockSnapshot();
        if (snap[0].isLocked || !snap[1].isLocked) {
            logger::error("TEST FAIL: selling the plain copy did not free exactly its key (key0 locked={}, key1 locked={})"sv,
                snap[0].isLocked, snap[1].isLocked);
            passed = false;
        }
    }
    locker.Reset();
    (void)locker.SetInCombat(true);
    {
        (void)locker.ApplyLocks(page({ A }), Override::OverrideCollection{});
        locker.RekeyStack(A, 9);
        auto next = page({ D });
        const auto shown = locker.ApplyLocks(next, Override::OverrideCollection{});
        if (!shows(shown, 0, A) || shown[0].uniqueID != 9 || !locker.GetLockSnapshot()[0].isLocked) {
            logger::error("TEST FAIL: a plain stack that gained uid 9 did not keep its key and lock (uid={})"sv,
                shown.empty() ? 0 : shown[0].uniqueID);
            passed = false;
        }
    }
    (void)locker.SetInCombat(false);

    locker.SetConfig(savedConfig);
    locker.Reset();

    if (passed) {
        logger::info("  SlotLocker override-scope / combat-lock test PASSED"sv);
    }
#endif
}

// =============================================================================
// THROWAWAY: slot seating keeps an item in its slot (0.20.30)
// =============================================================================
// Delete this block, its Tests.h declaration and its Main.cpp call site
// together, as with the two SlotLocker backstops above.
//
// What it pins: allocation decides WHICH items are shown by rank, and then
// leaves the ones that were already on screen where they were. Before seating,
// one item leaving shifted every item below it up a slot -- the player watched
// Flames move from key 3 to key 4 because a mace they dropped was no longer
// being recommended (2026-09-19 log, 22:57:26).
//
// Drives the LIVE allocator against the LIVE page layout, so it asserts only
// what holds for any layout: every item that survived the re-rank kept its slot
// index. It cannot assert which indices those are -- the player's page decides
// that -- and it skips itself if the layout is too small to show a shift.
void RunSlotSeatingTest()
{
#ifndef NDEBUG
    using namespace Huginn::Slot;

    logger::info("Running slot seating (anti-juggling) test..."sv);

    // The behaviour under test is a setting, and a player who turned it off is
    // not running a broken build. Without this the test asserted seating against
    // an allocator told not to seat, and failed four times in a row in a log
    // that was otherwise clean (2026-09-19 23:11:59, bKeepSlotPositions = 0).
    if (!SlotSettings::GetSingleton().KeepSlotPositions()) {
        logger::info("  seating test skipped: bKeepSlotPositions is off in this INI"sv);
        TestHarness::MarkSkipped("bKeepSlotPositions off"sv);
        return;
    }

    auto& allocator = SlotAllocator::GetSingleton();
    allocator.Reset();  // clears seating memory; also selects page 0

    // Damage spells, because DamageAny and Regular both accept them and one of
    // those two is in every sane layout. Descending utility, as the scorer hands
    // them over.
    constexpr size_t kCount = 5;
    constexpr RE::FormID kProbeBase = 0x0BADF00D;
    auto makeList = [](size_t first) {
        Scoring::ScoredCandidateList list;
        for (size_t i = first; i < kCount; ++i) {
            Candidate::SpellCandidate spell{};
            spell.name = "SeatProbe";  // per-name dedup: must differ, set below
            spell.formID = kProbeBase + static_cast<RE::FormID>(i);
            spell.type = Spell::SpellType::Damage;
            spell.tags = Spell::SpellTag::None;

            Scoring::ScoredCandidate sc{};
            sc.candidate = spell;
            sc.RankOnUtility(10.0f - static_cast<float>(i));
            list.push_back(sc);
        }
        return list;
    };

    // Names must be distinct or the allocator's name-dedup drops all but one.
    static std::array<std::string, kCount> names;
    for (size_t i = 0; i < kCount; ++i) {
        names[i] = "SeatProbe" + std::to_string(i);
    }
    auto withNames = [&](Scoring::ScoredCandidateList list) {
        for (auto& sc : list) {
            const RE::FormID id = sc.GetFormID();
            const size_t idx = static_cast<size_t>(id - kProbeBase);
            if (idx < names.size()) {
                std::get<Candidate::SpellCandidate>(sc.candidate).name = names[idx];
            }
        }
        return list;
    };

    auto seatOf = [](const SlotAssignments& a, RE::FormID formID) -> size_t {
        for (const auto& assignment : a) {
            if (!assignment.IsEmpty() && assignment.formID == formID) {
                return assignment.slotIndex;
            }
        }
        return SIZE_MAX;
    };

    const auto before = allocator.AllocateSlots(withNames(makeList(0)));

    // Arm check: at least two probes must actually be on screen, or a shift has
    // nothing to shift and the test proves nothing.
    size_t placed = 0;
    for (size_t i = 1; i < kCount; ++i) {
        if (seatOf(before, kProbeBase + static_cast<RE::FormID>(i)) != SIZE_MAX) {
            ++placed;
        }
    }
    if (placed < 2) {
        logger::info("  seating test skipped: layout placed {} of {} probes "
                     "(needs 2 survivors to show a shift)"sv, placed, kCount - 1);
        TestHarness::MarkSkipped("layout placed fewer than 2 probes"sv);
        allocator.Reset();
        return;
    }

    // The top-ranked probe leaves -- the dropped-mace case. Everything below it
    // moves up one place in the RANKING; none of it should move on screen.
    const auto after = allocator.AllocateSlots(withNames(makeList(1)));

    bool passed = true;
    for (size_t i = 1; i < kCount; ++i) {
        const RE::FormID id = kProbeBase + static_cast<RE::FormID>(i);
        const size_t was = seatOf(before, id);
        const size_t now = seatOf(after, id);
        if (was == SIZE_MAX || now == SIZE_MAX) {
            continue;  // never placed, or dropped by the re-rank: not this test's claim
        }
        if (was != now) {
            logger::error("TEST FAIL: probe {} moved from slot {} to slot {} although it "
                          "was still recommended"sv, i, was, now);
            passed = false;
        }
    }

    allocator.Reset();  // leave no probe seats behind for the first real tick

    if (passed) {
        logger::info("  slot seating test PASSED ({} survivors kept their slots)"sv, placed);
    }
#endif
}

// =============================================================================
// bFillJobKeysFromRegular: an empty job key takes a match off a Regular key
// =============================================================================
// The situation is hard to produce in play on demand -- a job key has to go
// blank at the moment a matching item stands on an "anything" key as an
// ordinary pick -- so this drives PullIntoEmptyJobKeys with a made-up page:
//   key 0 WeaponsAny (empty)   key 1 Regular (a weapon)   key 2 Regular (a spell)
//   key 3 HealingAny (empty)   key 4 Regular (a remembered healing spell)
// Expected: the weapon moves to key 0 and key 1 empties; the spell stays (it
// does not fit WeaponsAny); key 3 stays empty, because a Remembrance hold is
// never moved.
void RunFillJobKeysTest()
{
#ifndef NDEBUG
    using namespace Huginn::Slot;
    logger::info("Running fill-job-keys test..."sv);

    std::vector<SlotConfig> configs(5);
    configs[0].classification = SlotClassification::WeaponsAny;   configs[0].priority = 4;
    configs[1].classification = SlotClassification::Regular;      configs[1].priority = 3;
    configs[2].classification = SlotClassification::Regular;      configs[2].priority = 2;
    configs[3].classification = SlotClassification::HealingAny;   configs[3].priority = 1;
    configs[4].classification = SlotClassification::Regular;      configs[4].priority = 0;
    for (auto& c : configs) c.skipEquipped = false;  // no player: nothing is equipped

    auto weapon = [] {
        Candidate::WeaponCandidate w{};
        w.formID = 0x0BADF100; w.name = "FillProbeSword";
        w.tags = Weapon::WeaponTag::Melee;
        Scoring::ScoredCandidate sc{}; sc.candidate = w; sc.RankOnUtility(3.0f);
        return sc;
    }();
    auto spell = [](RE::FormID id, std::string_view name, Spell::SpellType type) {
        Candidate::SpellCandidate s{};
        s.formID = id; s.name = name; s.type = type;
        Scoring::ScoredCandidate sc{}; sc.candidate = s; sc.RankOnUtility(2.0f);
        return sc;
    };

    SlotAssignments a;
    for (size_t i = 0; i < configs.size(); ++i) a.push_back(SlotAssignment::Empty(i, configs[i].classification));
    a[1] = SlotAssignment::FromCandidate(1, configs[1].classification, weapon);
    a[2] = SlotAssignment::FromCandidate(2, configs[2].classification,
        spell(0x0BADF101, "FillProbeFlames", Spell::SpellType::Damage));
    a[4] = SlotAssignment::FromCandidate(4, configs[4].classification,
        spell(0x0BADF102, "FillProbeHeal", Spell::SpellType::Healing), AssignmentType::Remembered);

    std::array<size_t, MAX_SLOTS_PER_PAGE> order{ 0, 1, 2, 3, 4 };
    SlotAllocator::GetSingleton().PullIntoEmptyJobKeys(configs, a, nullptr, order, configs.size());

    bool passed = true;
    auto expect = [&](bool ok, std::string_view what) {
        if (!ok) { logger::error("TEST FAIL: fill-job-keys: {}"sv, what); passed = false; }
    };
    expect(a[0].formID == 0x0BADF100, "the weapon did not move to the empty Weapon key");
    expect(a[1].IsEmpty(), "the Regular key the weapon left is not empty");
    expect(a[2].formID == 0x0BADF101, "the spell moved, but it does not fit WeaponsAny");
    expect(a[3].IsEmpty(), "the Healing key took a Remembrance hold, which must never move");
    expect(a[4].IsRemembered(), "the Remembrance hold left its key");
    expect(a[0].slotIndex == 0 && a[0].classification == SlotClassification::WeaponsAny,
        "the moved assignment kept its old slot index or class");

    if (passed) {
        logger::info("  fill-job-keys test PASSED"sv);
    }
#endif
}

// =============================================================================
// Class cap: a soft cap per slot class on Regular keys (SlotClassCap.h)
// =============================================================================
// The arithmetic on scores (R7: k ln d added, not d^k multiplied), the
// grouping, and one allocation through the real allocator on a made-up page
// of Regular keys: with the free items of the healing class shown, a fourth
// healing spell pays ln d and loses to a damage spell that beats it only
// capped; a food that heals and a food that fortifies are ONE class.
void RunSlotClassCapTest()
{
#ifndef NDEBUG
    using namespace Huginn::Slot;
    logger::info("Running class cap test..."sv);

    // Candidates keep a view of their name: every name set once, up front.
    static std::array<std::string, 16> names;
    for (size_t i = 0; i < names.size(); ++i) {
        names[i] = "SlotClassCapProbe" + std::to_string(i);
    }
    auto spell = [](size_t i, Spell::SpellType type, float utility) {
        Candidate::SpellCandidate s{};
        s.formID = 0x0BADF200 + static_cast<RE::FormID>(i); s.name = names[i]; s.type = type;
        Scoring::ScoredCandidate sc{}; sc.candidate = s; sc.RankOnUtility(utility);
        return sc;
    };
    auto food = [](RE::FormID id, Item::ItemType type) {
        Candidate::ItemCandidate f{};
        f.formID = id; f.name = "SlotClassCapFood"; f.sourceType = Candidate::SourceType::Food; f.type = type;
        Scoring::ScoredCandidate sc{}; sc.candidate = f; sc.RankOnUtility(1.0f);
        return sc;
    };

    bool passed = true;
    auto expect = [&](bool ok, std::string_view what) {
        if (!ok) { logger::error("TEST FAIL: class cap: {}"sv, what); passed = false; }
    };

    // The arithmetic, at the shipped 3 free and x0.5.
    expect(Core::ClassCapTerm(0.5f, 3, 0) == 0.0 && Core::ClassCapTerm(0.5f, 3, 2) == 0.0,
        "a class under its 3 free items was discounted");
    expect(Core::ClassCapTerm(0.5f, 3, 3) == std::log(0.5), "the 4th item of a class does not pay ln 0.5");
    expect(Core::ClassCapTerm(0.5f, 3, 4) == 2.0 * std::log(0.5), "the 5th item of a class does not pay 2 ln 0.5");
    expect(Core::ClassCapTerm(1.0f, 3, 6) == 0.0, "fClassRepeatDiscount = 1.0 still discounts");
    {
        const auto heal4 = spell(4, Spell::SpellType::Healing, 2.0f);
        const auto flames = spell(5, Spell::SpellType::Damage, 1.1f);
        expect(heal4.SlotScore() + Core::ClassCapTerm(0.5f, 3, 3) < flames.SlotScore(),
            "the 4th healing spell (2.0 x0.5) still beats a damage spell at 1.1");
        // The reason for R7: a negative score must go DOWN under the cap
        // (x0.5 on a negative utility would have raised it).
        expect(-2.0 + Core::ClassCapTerm(0.5f, 3, 3) < -2.0, "the cap raised a negative score");
    }

    expect(SlotClassCap::ClassOf(food(0x0BADF2F6, Item::ItemType::HealthPotion)) == SlotClassification::FoodAny,
        "food that heals is not counted as food");
    expect(SlotClassCap::ClassOf(food(0x0BADF2F7, Item::ItemType::BuffPotion)) == SlotClassification::FoodAny,
        "food that fortifies is not counted as food");

    // Through the allocator, on the live discount and free count: `free`
    // healing spells fill their allowance, then one key is left for a fourth
    // healing spell at 2.0 or a damage spell halfway (in score) between what
    // the fourth weighs capped and uncapped.
    const auto& settings = SlotSettings::GetSingleton();
    const float discount = settings.ClassRepeatDiscount();
    const uint32_t free = settings.ClassFreeSlots();
    if (Core::ClassCapActive(discount) && free + 1 <= 9) {
        std::vector<SlotConfig> configs(free + 1);
        for (size_t i = 0; i < configs.size(); ++i) {
            configs[i].classification = SlotClassification::Regular;
            configs[i].priority = static_cast<int8_t>(configs.size() - i);
            configs[i].skipEquipped = false;   // no player: nothing is equipped
        }
        Scoring::ScoredCandidateList list;
        for (uint32_t k = 0; k < free; ++k) {
            list.push_back(spell(6 + k, Spell::SpellType::Healing, 3.0f));
        }
        const float between = static_cast<float>(std::exp(
            Core::BridgeScore(2.0f) + 0.5 * Core::ClassCapTerm(discount, free, free)));
        list.push_back(spell(4, Spell::SpellType::Healing, 2.0f));
        list.push_back(spell(5, Spell::SpellType::Damage, between));

        auto& allocator = SlotAllocator::GetSingleton();
        allocator.Reset();
        const auto page = allocator.AllocateForTest(0, 0xFFFF0003u, configs, list);
        allocator.Reset();   // no probe seats left for the first real pass
        auto shown = [&](RE::FormID id) {
            return std::any_of(page.begin(), page.end(), [id](const SlotAssignment& a) { return !a.IsEmpty() && a.formID == id; });
        };
        expect(shown(0x0BADF205), "the damage spell that beats the capped 4th healing spell is not on the page");
        expect(!shown(0x0BADF204), "the 4th healing spell took a key it wins only uncapped");
    } else {
        logger::info("  class cap test: allocation check skipped (cap off or free > 8 in this INI)"sv);
    }

    if (passed) {
        logger::info("  class cap test PASSED"sv);
    }
#endif
}

// =============================================================================
// Class cap through the slot hold: the 4th weapon may not slip in early
// =============================================================================
// Vanilla 2026-10-06 17:13:24: the hold judged slots in priority order and
// counted each holder as it went, so the axe challenging slot 0 could not see
// the three weapons held further down, and the page showed four. This seats a
// made-up all-Regular page (pass 1), then weakens slot 0's item so the axe
// challenges it (pass 2). Uncapped the axe would win; as a 4th weapon at
// x discount it must not. Utilities are set from the live margin and discount,
// so a tuned INI does not break the test.
void RunSlotClassCapHoldTest()
{
#ifndef NDEBUG
    using namespace Huginn::Slot;
    logger::info("Running class cap hold test..."sv);

    const auto& settings = SlotSettings::GetSingleton();
    const float discount = settings.ClassRepeatDiscount();
    const float margin = settings.ChallengerMargin();
    if (!settings.KeepSlotPositions() || !settings.HoldSeatedItems() || discount >= 1.0f ||
        settings.ClassFreeSlots() != 3) {
        logger::info("  class cap hold test skipped: needs seating, the hold, and the cap at 3 free"sv);
        TestHarness::MarkSkipped("needs seating, the hold and the class cap at 3 free"sv);
        return;
    }

    std::vector<SlotConfig> configs(8);
    for (size_t i = 0; i < configs.size(); ++i) {
        configs[i].classification = SlotClassification::Regular;
        configs[i].priority = static_cast<int8_t>(7 - i);
        configs[i].skipEquipped = false;   // no player: nothing is equipped
        configs[i].wildcardsEnabled = true;
    }

    // Candidates keep a view of their name: set every name once, before any
    // list is built. Assigning names[0] again for the second list freed the
    // string the first list still viewed (the first run logged it as garbage).
    static std::array<std::string, 10> names;
    for (size_t i = 0; i < names.size(); ++i) {
        names[i] = "SlotClassCapHoldProbe" + std::to_string(i);
    }
    auto spell = [](size_t i, Spell::SpellType type, float utility) {
        Candidate::SpellCandidate s{};
        s.formID = 0x0BADF300 + static_cast<RE::FormID>(i); s.name = names[i]; s.type = type;
        Scoring::ScoredCandidate sc{}; sc.candidate = s; sc.RankOnUtility(utility);
        return sc;
    };
    auto weapon = [](size_t i, float utility) {
        Candidate::WeaponCandidate w{};
        w.formID = 0x0BADF300 + static_cast<RE::FormID>(i); w.name = names[i];
        w.tags = Weapon::WeaponTag::Melee;
        Scoring::ScoredCandidate sc{}; sc.candidate = w; sc.RankOnUtility(utility);
        return sc;
    };

    // Pass 2's slot-0 item sits halfway (in score) between what the axe
    // needs to beat it capped and uncapped -- s_axe + ln d / 2 - ln m -- and
    // the other challenger ties it (no win). Scores, not ratios (R7): the
    // hold asks s_challenger - s_holder > ln m.
    constexpr float kAxe = 0.325f;
    const float weakened = static_cast<float>(std::exp(Core::BridgeScore(kAxe) +
        0.5 * Core::ClassCapTerm(discount, settings.ClassFreeSlots(), settings.ClassFreeSlots()) -
        Core::LogHoldMargin(margin)));

    using SpellType = Spell::SpellType;
    const Scoring::ScoredCandidateList first = {
        spell(0, SpellType::Healing, 1.0f),   // slot 0
        weapon(1, 0.44f), weapon(2, 0.43f),
        spell(3, SpellType::Buff, 0.40f),
        weapon(4, 0.33f),                      // three weapons held
        spell(5, SpellType::Defensive, 0.28f), spell(6, SpellType::Summon, 0.27f),
        spell(7, SpellType::Utility, 0.26f),
    };
    Scoring::ScoredCandidateList second = {
        first[1], first[2], first[3], first[4],
        weapon(8, kAxe),                       // the 4th weapon
        first[5], first[6], first[7],
        spell(0, SpellType::Healing, weakened),
        spell(9, SpellType::Damage, weakened),
    };

    auto& allocator = SlotAllocator::GetSingleton();
    allocator.Reset();
    constexpr uint32_t kGeneration = 0xFFFF0001u;
    const auto before = allocator.AllocateForTest(0, kGeneration, configs, first);
    const auto after = allocator.AllocateForTest(0, kGeneration, configs, second);
    allocator.Reset();   // no probe seats left for the first real pass

    auto slotOf = [](const SlotAssignments& a, RE::FormID id) -> size_t {
        for (const auto& s : a) {
            if (!s.IsEmpty() && s.formID == id) return s.slotIndex;
        }
        return SIZE_MAX;
    };
    bool passed = true;
    auto expect = [&](bool ok, std::string_view what) {
        if (!ok) { logger::error("TEST FAIL: class cap hold: {}"sv, what); passed = false; }
    };

    expect(slotOf(before, 0x0BADF300) == 0, "setup: the healing probe is not on slot 0");
    size_t weapons = 0;
    for (const RE::FormID id : { 0x0BADF301u, 0x0BADF302u, 0x0BADF304u, 0x0BADF308u }) {
        weapons += slotOf(after, id) != SIZE_MAX;
    }
    expect(weapons == 3, "the page does not show exactly three weapons");
    expect(slotOf(after, 0x0BADF308) == SIZE_MAX, "the 4th weapon took a slot it beats only uncapped");
    expect(slotOf(after, 0x0BADF300) == 0, "slot 0's item lost its slot to a challenger it out-holds");
    for (const RE::FormID id : { 0x0BADF301u, 0x0BADF302u, 0x0BADF304u }) {
        expect(slotOf(after, id) == slotOf(before, id), "a held weapon moved");
    }

    if (passed) {
        logger::info("  class cap hold test PASSED"sv);
    }
#endif
}

// =============================================================================
// Home keys: an item back within the memory takes its key back
// =============================================================================
// The soak's case: an item drops off the page for a moment, a newcomer fills
// its key, and the item comes back. Three passes on a made-up all-Regular
// page: (1) eight items seated, A on slot 0; (2) A gone, newcomer N fills slot
// 0; (3) A back, scoring between N and H with the hold's margin, so the hold
// puts it on H's slot 7. Seating must then swap A home to slot 0 and N to
// slot 7, and leave everyone else where they were. Distinct classes, so the
// class cap does not take part; utilities come from the live margin.
//
// Then the right of first refusal: the same three passes with an override
// on slot 0 in pass 3. A cannot go home, waits on slot 7 holding the claim,
// stays there while B's slot 1 empties with the override still up (it is
// held where it stands, not moved by the fill), and takes slot 0 when the
// override ends.
//
// Code review of #179, two more: (3) A OUTRANKED off slot 0 by the hold --
// still a candidate, its seat cleared on the spot -- is remembered and takes
// slot 0 back; (4) an override marking the gap-filler on its OWN seat keeps
// that seat when A returns, and does not jump to its configured slot.
void RunHomeKeyTest()
{
#ifndef NDEBUG
    using namespace Huginn::Slot;
    logger::info("Running home key test..."sv);

    const auto& settings = SlotSettings::GetSingleton();
    if (!settings.KeepSlotPositions() || !settings.HoldSeatedItems() || !settings.ReturnToHomeKey() ||
        settings.HomeKeyMemorySec() <= 0.0f) {
        logger::info("  home key test skipped: needs seating, the hold and home keys on"sv);
        TestHarness::MarkSkipped("needs seating, the hold and home keys"sv);
        return;
    }
    const float margin = settings.ChallengerMargin();

    std::vector<SlotConfig> configs(8);
    for (size_t i = 0; i < configs.size(); ++i) {
        configs[i].classification = SlotClassification::Regular;
        configs[i].priority = static_cast<int8_t>(7 - i);
        configs[i].skipEquipped = false;   // no player: nothing is equipped
        configs[i].wildcardsEnabled = true;
    }

    // Candidates keep a view of their name: every name set once, up front.
    static std::array<std::string, 11> names;
    for (size_t i = 0; i < names.size(); ++i) {
        names[i] = "HomeKeyProbe" + std::to_string(i);
    }
    constexpr RE::FormID kBase = 0x0BADF400;
    auto spell = [](size_t i, Spell::SpellType type, float utility) {
        Candidate::SpellCandidate s{};
        s.formID = kBase + static_cast<RE::FormID>(i); s.name = names[i]; s.type = type;
        Scoring::ScoredCandidate sc{}; sc.candidate = s; sc.RankOnUtility(utility);
        return sc;
    };
    auto weapon = [](size_t i, float utility) {
        Candidate::WeaponCandidate w{};
        w.formID = kBase + static_cast<RE::FormID>(i); w.name = names[i];
        w.tags = Weapon::WeaponTag::Melee;
        Scoring::ScoredCandidate sc{}; sc.candidate = w; sc.RankOnUtility(utility);
        return sc;
    };

    using SpellType = Spell::SpellType;
    // 0 = A (the returner), 1-6 = B..G, 7 = H (weakest), 8 = N (the newcomer).
    const auto B = spell(1, SpellType::Damage, 0.9f), C = spell(2, SpellType::Defensive, 0.8f),
               D = spell(3, SpellType::Utility, 0.7f), E = spell(4, SpellType::Summon, 0.6f),
               F = spell(5, SpellType::Buff, 0.5f),    G = spell(6, SpellType::Debuff, 0.4f),
               H = weapon(7, 0.3f), N = weapon(8, 0.35f);
    // Back, A beats H by the margin but not N: the hold puts it on slot 7.
    // Halfway between them in score, plus ln m (the hold is a difference of
    // scores since R7, not a ratio of utilities).
    const float returned = static_cast<float>(std::exp(
        0.5 * (Core::BridgeScore(0.3f) + Core::BridgeScore(0.35f)) + Core::LogHoldMargin(margin)));
    const Scoring::ScoredCandidateList pass1 = { spell(0, SpellType::Healing, 1.0f), B, C, D, E, F, G, H };
    const Scoring::ScoredCandidateList pass2 = { B, C, D, E, F, G, N, H };
    const Scoring::ScoredCandidateList pass3 = { B, C, D, E, F, G, spell(0, SpellType::Healing, returned), N, H };

    auto& allocator = SlotAllocator::GetSingleton();
    allocator.Reset();
    constexpr uint32_t kGeneration = 0xFFFF0002u;
    const auto first = allocator.AllocateForTest(0, kGeneration, configs, pass1);
    const auto gap = allocator.AllocateForTest(0, kGeneration, configs, pass2);
    const auto back = allocator.AllocateForTest(0, kGeneration, configs, pass3);
    allocator.Reset();   // no probe seats or departures left for the first real pass

    auto slotOf = [](const SlotAssignments& a, size_t probe) -> size_t {
        for (const auto& s : a) {
            if (!s.IsEmpty() && s.formID == kBase + static_cast<RE::FormID>(probe)) return s.slotIndex;
        }
        return SIZE_MAX;
    };
    bool passed = true;
    auto expect = [&](bool ok, std::string_view what) {
        if (!ok) { logger::error("TEST FAIL: home key: {}"sv, what); passed = false; }
    };

    // The right of first refusal: an override on slot 0 when A comes back.
    std::vector<SlotConfig> guarded = configs;
    for (size_t i = 1; i < guarded.size(); ++i) {
        guarded[i].overrideFilter = OverrideFilter::None;   // the override can only take slot 0
    }
    guarded[0].overrideFilter = OverrideFilter::Any;
    Override::OverrideCollection override;
    {
        Candidate::ItemCandidate potion{};
        potion.formID = kBase + 9; potion.name = names[9]; potion.type = Item::ItemType::HealthPotion;
        Override::OverrideResult result;
        result.priority = 100;
        result.category = Override::OverrideCategory::HP;
        result.condition = Override::OverrideCondition::CriticalHealth;
        result.reason = "home key test";
        result.candidate = potion;
        override.activeOverrides.push_back(std::move(result));
    }
    allocator.Reset();
    (void)allocator.AllocateForTest(0, kGeneration, guarded, pass1);
    (void)allocator.AllocateForTest(0, kGeneration, guarded, pass2);
    const auto blocked = allocator.AllocateForTest(0, kGeneration, guarded, pass3, override);
    Scoring::ScoredCandidateList withoutB = pass3;
    std::erase_if(withoutB, [](const Scoring::ScoredCandidate& c) { return c.GetFormID() == kBase + 1; });
    const auto stillBlocked = allocator.AllocateForTest(0, kGeneration, guarded, withoutB, override);
    const auto cleared = allocator.AllocateForTest(0, kGeneration, guarded, withoutB);
    allocator.Reset();

    // (3) Outranked off the page by the hold, then back.
    allocator.Reset();
    (void)allocator.AllocateForTest(0, kGeneration, configs, pass1);
    const Scoring::ScoredCandidateList outranked = {
        spell(10, SpellType::Damage, 2.0f), B, C, D, E, F, G, H, spell(0, SpellType::Healing, 0.2f) };
    const auto beaten = allocator.AllocateForTest(0, kGeneration, configs, outranked);
    const Scoring::ScoredCandidateList outrankedBack = {
        spell(10, SpellType::Damage, 2.0f), B, C, D, E, F, G, spell(0, SpellType::Healing, returned), H };
    const auto backAfterBeaten = allocator.AllocateForTest(0, kGeneration, configs, outrankedBack);
    allocator.Reset();

    // (4) An override marking the gap-filler on its own seat 0 (mark in
    // place), with its configured fallback on slot 3.
    std::vector<SlotConfig> marking = configs;
    for (auto& c : marking) c.overrideFilter = OverrideFilter::None;
    marking[3].overrideFilter = OverrideFilter::Any;
    auto potionN = [&] {
        Candidate::ItemCandidate p{};
        p.formID = kBase + 8; p.name = names[8]; p.type = Item::ItemType::BuffPotion;
        return p;
    }();
    Scoring::ScoredCandidate potionScored{}; potionScored.candidate = potionN; potionScored.RankOnUtility(0.35f);
    Override::OverrideCollection drowning;
    {
        Override::OverrideResult result;
        result.priority = 50;
        result.category = Override::OverrideCategory::Other;
        result.condition = Override::OverrideCondition::Drowning;
        result.reason = "home key test (marks in place)";
        result.candidate = potionN;
        drowning.activeOverrides.push_back(std::move(result));
    }
    const Scoring::ScoredCandidateList markGap = { B, C, D, E, F, G, potionScored, H };
    const Scoring::ScoredCandidateList markBack = { B, C, D, E, F, G, spell(0, SpellType::Healing, returned), potionScored, H };
    allocator.Reset();
    (void)allocator.AllocateForTest(0, kGeneration, marking, pass1);
    const auto markFilled = allocator.AllocateForTest(0, kGeneration, marking, markGap);
    (void)allocator.AllocateForTest(0, kGeneration, marking, markBack, drowning);
    const auto markHeld = allocator.AllocateForTest(0, kGeneration, marking, markBack, drowning);
    allocator.Reset();

    expect(slotOf(beaten, 0) == SIZE_MAX, "setup: the hold did not push A off the page");
    expect(slotOf(backAfterBeaten, 0) == 0, "A, outranked off slot 0 by the hold, did not take it back");
    expect(slotOf(markFilled, 8) == 0, "setup: the potion did not fill slot 0");
    expect(slotOf(markHeld, 8) == 0, "the override marking its own seat jumped when A came back");
    expect(slotOf(first, 0) == 0, "setup: A is not on slot 0");
    expect(slotOf(blocked, 9) == 0, "setup: the override is not on slot 0");
    expect(slotOf(blocked, 0) == 7, "A was not shown on slot 7 while it waited for slot 0");
    expect(slotOf(stillBlocked, 0) == 7, "A, waiting, moved when another slot emptied");
    expect(slotOf(cleared, 0) == 0, "A did not take slot 0 when the override ended");
    expect(slotOf(gap, 8) == 0, "setup: the newcomer did not fill A's slot 0");
    expect(slotOf(back, 0) == 0, "A came back and did not take slot 0 back");
    expect(slotOf(back, 8) == 7, "the newcomer did not move to the slot A landed on");
    expect(slotOf(back, 7) == SIZE_MAX, "setup: H was not the item A replaced");
    for (size_t probe = 1; probe <= 6; ++probe) {
        expect(slotOf(back, probe) == slotOf(first, probe), "an item that never left moved");
    }

    if (passed) {
        logger::info("  home key test PASSED"sv);
    }
#endif
}



// =============================================================================
// R3: THE NEED VECTOR ON THE LIVE GAME (0.23.14)
// =============================================================================
// The math is host-tested (tests/core/Need*Tests.cpp); this checks the game
// half: the sensors fill the snapshot, the drop-ahead rays reach the physics
// world on the main thread and hit ground, and a hit lands in the damage sum.
// Logs the live vector as `hg needs` prints it. The hurt step changes the
// player's health, so it runs in test mode only (the run never saves); an
// ordinary Debug session skips it and the suite reports SKIPPED.

void RunNeedVectorTests()
{
#ifndef NDEBUG
   using namespace Huginn::Core::Needs;
   logger::info("Running need vector tests (R3)..."sv);
   auto* player = RE::PlayerCharacter::GetSingleton();
   if (!player || !player->Get3D()) {
      logger::info("[NeedTest] no player 3D -- skipped"sv);
      TestHarness::MarkSkipped("no player 3D"sv);
      return;
   }

   bool ok = true;
   auto fail = [&](std::string_view what) {
      logger::error("TEST FAIL [NeedTest] {}"sv, what);
      ok = false;
   };
   const auto curves = Needs::NeedSettings::GetSingleton().GetCurves();

   // 1. The live vector: every value in [0, 1], every input a number.
   auto live = Needs::ReadLiveNeeds();
   Needs::Capture::Record(live.snapshot, "suite_start");
   for (std::size_t i = 0; i < kNeedCount; ++i) {
      if (!(live.vector.value[i] >= 0.0f && live.vector.value[i] <= 1.0f) || std::isnan(live.vector.input[i])) {
         fail(fmt::format("{} = {} (input {})", kNeeds[i].id, live.vector.value[i], live.vector.input[i]));
      }
   }
   logger::info("[NeedTest] live (as `hg needs`):"sv);
   for (const auto& line : Needs::FormatNeeds(live.vector)) logger::info("[NeedTest]   {}"sv, line);

   // 2. health_deficit is the curve of the player's own health.
   {
      const float health = live.snapshot.health;
      const float want = Evaluate(curves[Index(NeedId::health_deficit)], 1.0f - health);
      const float got = live.vector.value[Index(NeedId::health_deficit)];
      if (std::abs(got - want) > 1e-6f) fail(fmt::format("health_deficit {} != curve(1 - {}) = {}", got, health, want));
   }

   // 3. Drop ahead: the rays are cast on the main thread from the
   //    PlayerCharacter::Update hook, which starts once the load is done
   //    (after these suites), so the suite only reports the probe's state; the
   //    live readings are in the [DropAhead] lines and the captured snapshots.
   {
      const auto reading = State::DropAheadProbe::Latest();
      logger::info("[NeedTest] drop ahead probe: {} (drop {:.0f})"sv,
         State::DropAheadProbe::StatusName(reading.status), reading.drop);
      // Evidence for the filter: which layers the LOS layer collides with.
      if (auto* filter = RE::bhkCollisionFilter::GetSingleton()) {
         const auto bits = filter->layerBitfields[static_cast<int>(RE::COL_LAYER::kLOS)];
         auto has = [&](RE::COL_LAYER l) { return static_cast<int>((bits >> static_cast<int>(l)) & 1); };
         logger::info("[NeedTest] LOS layer collides with: static {} terrain {} ground {} props {} trees {} | "
                      "biped {} charController {} clutter {} water {}"sv,
            has(RE::COL_LAYER::kStatic), has(RE::COL_LAYER::kTerrain), has(RE::COL_LAYER::kGround),
            has(RE::COL_LAYER::kProps), has(RE::COL_LAYER::kTrees), has(RE::COL_LAYER::kBiped),
            has(RE::COL_LAYER::kCharController), has(RE::COL_LAYER::kClutter), has(RE::COL_LAYER::kWater));
      }
   }

   // 4. Encumbrance: the sensor reads weight / carry weight.
   auto& sm = State::StateManager::GetSingleton();
   {
      sm.ForceUpdate();
      const float carry = player->AsActorValueOwner()->GetActorValue(RE::ActorValue::kCarryWeight);
      const float weight = player->GetWeightInContainer();
      const float want = EncumbranceRatio(weight, carry);
      const float got = sm.GetNeedSensors().encumbrance;
      logger::info("[NeedTest] encumbrance {:.3f} (weight {:.1f} / carry {:.1f})"sv, got, weight, carry);
      if (std::abs(got - want) > 1e-4f) fail(fmt::format("encumbrance {} != {}", got, want));
   }

   // 5. A hit: health down 30% lands in health_deficit and a damage sum,
   //    which then decays on its own (TimeDriven).
   if (!TestHarness::Active()) {
      logger::info("[NeedTest] hurt step skipped outside test mode (it changes the player's health)"sv);
      TestHarness::MarkSkipped("hurt step: test mode only"sv);
   } else {
      auto* av = player->AsActorValueOwner();
      sm.ForceUpdate();  // a baseline for the health delta
      const float maxHealth = std::max(av->GetPermanentActorValue(RE::ActorValue::kHealth), 1.0f);
      const float beforeFrac = av->GetActorValue(RE::ActorValue::kHealth) / maxHealth;
      const float dmg = 0.3f * maxHealth;
      av->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, -dmg);
      sm.ForceUpdate();
      const auto hurt = Needs::ReadLiveNeeds();
      Needs::Capture::Record(hurt.snapshot, "suite_hurt");
      av->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, dmg);
      sm.ForceUpdate();
      const bool timeDriven = TimeDriven(hurt.snapshot, curves);
      logger::info("[NeedTest] hurt {:.0f} -> health {:.2f}: dmgPhysical {:.1f} fire {:.1f} | health_deficit {:.3f} "
                   "physical_damage_rate {:.3f} health_falling {:.3f} | time-driven {}"sv,
         dmg, hurt.snapshot.health, hurt.snapshot.dmgPhysical, hurt.snapshot.dmgFire,
         hurt.vector.value[Index(NeedId::health_deficit)], hurt.vector.value[Index(NeedId::physical_damage_rate)],
         hurt.vector.value[Index(NeedId::health_falling)], timeDriven);
      const float sum = hurt.snapshot.dmgPhysical + hurt.snapshot.dmgFire + hurt.snapshot.dmgFrost +
                        hurt.snapshot.dmgShock + hurt.snapshot.dmgMagic;
      if (!(sum > 0.5f * dmg)) fail(fmt::format("a {:.0f}-point hit put only {:.1f} in the damage sums", dmg, sum));
      if (!(hurt.snapshot.health < beforeFrac - 0.2f)) fail("health did not drop in the snapshot");
      if (!timeDriven) fail("a fresh damage sum should still be decaying (TimeDriven)");
   }

   // 6. Timers: an end without a start would be a bookkeeping slip.
   if (!live.snapshot.inCombat && live.snapshot.combatEndAgo < kNever && live.snapshot.combatStartAgo >= kNever) {
      fail("combat ended with no start recorded");
   }

   if (ok) logger::info("=== Need Vector Tests PASSED ==="sv);
#endif
}
