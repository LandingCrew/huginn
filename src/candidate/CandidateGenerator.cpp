#include "CandidateGenerator.h"
#include "Profiling.h"
#include <algorithm>

namespace Huginn::Candidate
{
    // =========================================================================
    // SINGLETON
    // =========================================================================

    CandidateGenerator& CandidateGenerator::GetSingleton()
    {
        static CandidateGenerator instance;
        return instance;
    }

    CandidateGenerator::CandidateGenerator()
    {
        // Reserve gather buffer for typical inventory sizes.
        // This buffer persists across calls (never moved-from), so the
        // capacity is retained and only grows if a player has a huge inventory.
        m_gatherBuffer.reserve(1024);
    }

    // =========================================================================
    // INITIALIZATION
    // =========================================================================

    void CandidateGenerator::Initialize(
        Spell::SpellRegistry& spellRegistry,
        Item::ItemRegistry& itemRegistry,
        Weapon::WeaponRegistry& weaponRegistry,
        Scroll::ScrollRegistry& scrollRegistry,
        Apparel::ApparelRegistry& apparelRegistry)
    {
        m_spellRegistry = &spellRegistry;
        m_itemRegistry = &itemRegistry;
        m_weaponRegistry = &weaponRegistry;
        m_scrollRegistry = &scrollRegistry;
        m_apparelRegistry = &apparelRegistry;

        // Initialize cooldown durations from config
        m_cooldownMgr.SetDuration(SourceType::Spell, m_config.spellCooldown);
        m_cooldownMgr.SetDuration(SourceType::Potion, m_config.potionCooldown);
        m_cooldownMgr.SetDuration(SourceType::Scroll, m_config.scrollCooldown);
        m_cooldownMgr.SetDuration(SourceType::Weapon, m_config.weaponCooldown);
        m_cooldownMgr.SetDuration(SourceType::Ammo, m_config.ammoCooldown);
        m_cooldownMgr.SetDuration(SourceType::SoulGem, m_config.soulGemCooldown);
        m_cooldownMgr.SetDuration(SourceType::Food, m_config.foodCooldown);
        // No SourceType::Apparel duration on purpose. A cooldown means "you just
        // used this, stop offering it"; apparel is not used, it is worn, and the
        // isEquipped filter already removes what is on the player. The entry is
        // 0 because CooldownManager value-initializes m_durations -- it is not
        // 0 by virtue of being unassigned, which is what an earlier version of
        // this comment claimed of an array that had no initializer at all.

        // Create filters
        m_filters = std::make_unique<CandidateFilters>(m_cooldownMgr, m_config);

        m_initialized = true;

        logger::info("CandidateGenerator initialized");
    }

    void CandidateGenerator::Reset()
    {
        m_cooldownMgr.Clear();
        m_stats.Reset();
        m_gatherBuffer.clear();
        m_lastGathered.clear();
    }

    std::optional<CandidateVariant> CandidateGenerator::FindGathered(RE::FormID formID, uint16_t uniqueID) const
    {
        for (const auto& c : m_lastGathered) {
            if (GetFormID(c) == formID && GetUniqueID(c) == uniqueID) {
                return c;
            }
        }
        return std::nullopt;
    }

    void CandidateGenerator::RefreshConfigFromGlobal() noexcept
    {
        // Copy global config to local snapshot.
        // Safe because writes only occur when the update loop is paused.
        m_config = g_candidateConfig;

        // Re-sync cooldown durations with new config values
        m_cooldownMgr.SetDuration(SourceType::Spell, m_config.spellCooldown);
        m_cooldownMgr.SetDuration(SourceType::Potion, m_config.potionCooldown);
        m_cooldownMgr.SetDuration(SourceType::Scroll, m_config.scrollCooldown);
        m_cooldownMgr.SetDuration(SourceType::Weapon, m_config.weaponCooldown);
        m_cooldownMgr.SetDuration(SourceType::Ammo, m_config.ammoCooldown);
        m_cooldownMgr.SetDuration(SourceType::SoulGem, m_config.soulGemCooldown);
        m_cooldownMgr.SetDuration(SourceType::Food, m_config.foodCooldown);
        // No SourceType::Apparel duration on purpose. A cooldown means "you just
        // used this, stop offering it"; apparel is not used, it is worn, and the
        // isEquipped filter already removes what is on the player. The entry is
        // 0 because CooldownManager value-initializes m_durations -- it is not
        // 0 by virtue of being unassigned, which is what an earlier version of
        // this comment claimed of an array that had no initializer at all.
    }

    // =========================================================================
    // UPDATE
    // =========================================================================

    bool CandidateGenerator::Update(float deltaSeconds)
    {
        return m_cooldownMgr.Update(deltaSeconds);
    }

    void CandidateGenerator::StartCooldown(RE::FormID formID, SourceType type)
    {
        m_cooldownMgr.StartCooldown(formID, type);
    }

    // =========================================================================
    // MAIN GENERATION PIPELINE
    // =========================================================================

    std::vector<CandidateVariant> CandidateGenerator::GenerateCandidates(
        const State::PlayerActorState& player,
        float currentMagicka,
        const Core::Gate::Inputs& gates,
        std::span<const RE::FormID> heldIDs,
        std::vector<CandidateVariant>* heldAside,
        std::vector<Core::Filter::Dropped>* dropped,
        std::vector<Core::Facets::Subject>* subjects)
    {
        if (dropped) dropped->clear();
        if (subjects) subjects->clear();
        if (!m_initialized) {
            logger::warn("CandidateGenerator::GenerateCandidates called before Initialize()");
            return {};
        }

        const auto startTime = std::chrono::high_resolution_clock::now();

        m_stats.Reset();
        m_gatherBuffer.clear();   // capacity is retained from previous calls

        // Gather candidates from all registries into the persistent buffer.
        // No relevance metadata is stamped here: the per-tick display reason is
        // derived by the pipeline from the explanations of what the page shows
        // (R8.3, PipelineCoordinator::UpdateContextReason).
        // One Tracy zone per source: Pipeline::ScoreCandidates went from ~180 us
        // to ~4.8 ms per call (Debug, 2026-09-19 -> 2026-10-03) and the gather,
        // filter and scoring halves were all inside one zone.
        { Huginn_ZONE_NAMED("Gather::Spells");    GatherSpellCandidates(m_gatherBuffer, player); }
        { Huginn_ZONE_NAMED("Gather::Items");     GatherPotionCandidates(m_gatherBuffer, player); }
        { Huginn_ZONE_NAMED("Gather::Scrolls");   GatherScrollCandidates(m_gatherBuffer, player); }
        { Huginn_ZONE_NAMED("Gather::Weapons");   GatherWeaponCandidates(m_gatherBuffer, player); }
        { Huginn_ZONE_NAMED("Gather::Ammo");      GatherAmmoCandidates(m_gatherBuffer, player); }
        { Huginn_ZONE_NAMED("Gather::SoulGems");  GatherSoulGemCandidates(m_gatherBuffer, player); }
        { Huginn_ZONE_NAMED("Gather::Apparel");   GatherApparelCandidates(m_gatherBuffer, player, gates); }
        { Huginn_ZONE_NAMED("Gather::Torches");   GatherTorchCandidates(m_gatherBuffer, player); }

        // Kept whole for FindGathered: the filters below move survivors out of
        // m_gatherBuffer and drop the item just used (cooldown, full vitals,
        // active buff), which is exactly when a held key needs its new count.
        m_lastGathered = m_gatherBuffer;

        // Step 3: Filter gathered candidates into a local output vector.
        // Survivors are moved from m_gatherBuffer into output (one move per
        // candidate, no in-place erase_if chains).  m_gatherBuffer retains
        // its allocated capacity for the next call.
        std::vector<CandidateVariant> output;
        {
            Huginn_ZONE_NAMED("Candidates::Filter");
            m_filters->ApplyAllFilters(m_gatherBuffer, output, player, currentMagicka, gates, m_stats.filterStats,
                heldIDs, heldAside, dropped, subjects);
        }

        // Calculate generation time
        const auto endTime = std::chrono::high_resolution_clock::now();
        m_stats.generationTimeMs = std::chrono::duration<float, std::milli>(endTime - startTime).count();

        return output;  // NRVO — no move required
    }

    // =========================================================================
    // SPELL GATHERING
    // =========================================================================

    void CandidateGenerator::GatherSpellCandidates(
        std::vector<CandidateVariant>& out,
        const State::PlayerActorState& player)
    {
        if (!m_spellRegistry || m_spellRegistry->IsLoading()) {
            return;
        }

        // OPTIMIZATION: Zero-copy iteration via ForEach visitor pattern
        size_t count = 0;
        auto* playerRef = RE::PlayerCharacter::GetSingleton();

        // Drop the cost cache when a cost driver moved, or when it is old.
        if (playerRef) {
            static constexpr std::array<RE::ActorValue, 10> kDrivers{
                RE::ActorValue::kAlteration, RE::ActorValue::kConjuration,
                RE::ActorValue::kDestruction, RE::ActorValue::kIllusion,
                RE::ActorValue::kRestoration,
                RE::ActorValue::kAlterationModifier, RE::ActorValue::kConjurationModifier,
                RE::ActorValue::kDestructionModifier, RE::ActorValue::kIllusionModifier,
                RE::ActorValue::kRestorationModifier,
            };
            std::array<float, 10> drivers{};
            auto* avOwner = playerRef->AsActorValueOwner();
            for (size_t i = 0; i < kDrivers.size(); ++i) {
                drivers[i] = avOwner->GetActorValue(kDrivers[i]);
            }
            const auto now = std::chrono::steady_clock::now();
            if (drivers != m_spellCosts.drivers || now - m_spellCosts.builtAt >= SPELL_COST_REFRESH) {
                m_spellCosts.costs.clear();
                m_spellCosts.drivers = drivers;
                m_spellCosts.builtAt = now;
            }
        }

        m_spellRegistry->ForEachSpell([&](const Spell::SpellData& spellData) {
            ++count;
            SpellCandidate candidate = SpellCandidate::FromSpellData(spellData);

            // Effective cost (perk/enchant-adjusted), from the cache when it
            // holds one; a newly learned spell is computed here once.
            const auto cached = playerRef ? m_spellCosts.costs.find(candidate.formID)
                                          : m_spellCosts.costs.end();
            if (cached != m_spellCosts.costs.end()) {
                candidate.effectiveCost = cached->second;
            } else {
                auto* form = RE::TESForm::LookupByID(candidate.formID);
                auto* spellItem = form ? form->As<RE::SpellItem>() : nullptr;
                candidate.effectiveCost = (spellItem && playerRef)
                    ? spellItem->CalculateMagickaCost(playerRef)
                    : static_cast<float>(candidate.baseCost);
                if (candidate.isConcentration && candidate.effectiveCost <= 0.0f) {
                    candidate.effectiveCost = static_cast<float>(candidate.baseCost);
                }
                // No player: the base cost is a placeholder, not worth keeping.
                if (playerRef) {
                    m_spellCosts.costs.emplace(candidate.formID, candidate.effectiveCost);
                }
            }

            candidate.isEquipped = player.IsSpellEquipped(candidate.formID);
            out.push_back(std::move(candidate));
        });
        m_stats.spellsScanned = count;
    }

    // =========================================================================
    // POTION GATHERING
    // =========================================================================

    void CandidateGenerator::GatherPotionCandidates(
        std::vector<CandidateVariant>& out,
        const State::PlayerActorState& /*player*/)
    {
        if (!m_itemRegistry) {
            logger::warn("[CandidateGenerator] GatherPotionCandidates: m_itemRegistry is null");
            return;
        }
        if (m_itemRegistry->IsLoading()) {
            logger::debug("[CandidateGenerator] GatherPotionCandidates: registry is loading, skipping");
            return;
        }

        // OPTIMIZATION: Zero-copy iteration via ForEach visitor pattern
        size_t count = 0;
        m_itemRegistry->ForEachItem([&](const Item::InventoryItem& invItem) {
            // Skip soul gems (handled separately)
            if (invItem.data.type == Item::ItemType::SoulGem) {
                return;  // continue to next item
            }
            ++count;

            ItemCandidate candidate = ItemCandidate::FromInventoryItem(invItem);

            // Stage 1g: baseRelevance removed (R8.3: ranked on the choice score)
            // Stage 1g: preference multipliers removed

            out.push_back(std::move(candidate));
        });
        m_stats.potionsScanned = count;

        // Log item candidate count (transition-only)
        static size_t lastCount = SIZE_MAX;
        if (count != lastCount) {
            logger::info("[CandidateGenerator] GatherPotionCandidates: {} items scanned from registry", count);
            lastCount = count;
        }
    }

    // =========================================================================
    // WEAPON GATHERING
    // =========================================================================

    void CandidateGenerator::GatherWeaponCandidates(
        std::vector<CandidateVariant>& out,
        const State::PlayerActorState& /*player*/)
    {
        if (!m_weaponRegistry) {
            logger::warn("[CandidateGenerator] GatherWeaponCandidates: m_weaponRegistry is null");
            return;
        }
        if (m_weaponRegistry->IsLoading()) {
            logger::debug("[CandidateGenerator] GatherWeaponCandidates: registry is loading, skipping");
            return;
        }

        // OPTIMIZATION: Zero-copy iteration via ForEach visitor pattern
        size_t count = 0;
        size_t favoritedCount = 0;
        m_weaponRegistry->ForEachWeapon([&](const Weapon::InventoryWeapon& invWeapon) {
            ++count;
            if (invWeapon.isFavorited) ++favoritedCount;
            WeaponCandidate candidate = WeaponCandidate::FromInventoryWeapon(invWeapon);

            // Stage 1g: baseRelevance removed (R8.3: ranked on the choice score)

            out.push_back(std::move(candidate));
        });
        m_stats.weaponsScanned = count;

        // Debug: Log weapon candidate generation (only when count changes)
        static size_t lastCount = 0;
        static size_t lastFav = 0;
        if (count != lastCount || favoritedCount != lastFav) {
            logger::info("[CandidateGenerator] GatherWeaponCandidates: {} weapons ({} favorited)",
                count, favoritedCount);
            lastCount = count;
            lastFav = favoritedCount;
        }
    }

    // =========================================================================
    // AMMO GATHERING
    // =========================================================================

    void CandidateGenerator::GatherAmmoCandidates(
        std::vector<CandidateVariant>& out,
        const State::PlayerActorState& player)
    {
        if (!m_weaponRegistry || m_weaponRegistry->IsLoading()) {
            return;
        }

        // OPTIMIZATION: Zero-copy iteration via ForEach visitor pattern
        size_t count = 0;
        m_weaponRegistry->ForEachAmmo([&](const Weapon::InventoryAmmo& invAmmo) {
            ++count;
            AmmoCandidate candidate = AmmoCandidate::FromInventoryAmmo(invAmmo);
            // Equipped-ness from the equipment poll, not the registry's
            // 500 ms refresh -- the same source spells use. Right after a swap
            // the registry still named the OLD arrows equipped: the new ones
            // showed on a key and the old ones could not return to theirs
            // (2026-09-28 16:23:41).
            candidate.isEquipped = candidate.formID == player.equippedAmmoFormID;
            // And the count, for the same reason: a bow slot prints the poll's
            // count while this one came from the registry's 500 ms refresh, so
            // a widget showing both read `Long Bow - [11]` beside `Iron Arrow -
            // [12]` after every shot. The poll counts the equipped ammo whenever
            // there is any, into exactly one of the two fields. Unequipped ammo
            // keeps the registry's count -- the poll knows nothing about it.
            if (candidate.isEquipped && candidate.formID != 0) {
                candidate.count = player.arrowCount + player.boltCount;
            }

            // Stage 1g: baseRelevance removed (R8.3: ranked on the choice score)

            out.push_back(std::move(candidate));
        });
        m_stats.ammoScanned = count;
    }

    // =========================================================================
    // SCROLL GATHERING
    // =========================================================================

    void CandidateGenerator::GatherScrollCandidates(
        std::vector<CandidateVariant>& out,
        const State::PlayerActorState& /*player*/)
    {
        if (!m_scrollRegistry || m_scrollRegistry->IsLoading()) {
            return;
        }

        // OPTIMIZATION: Zero-copy iteration via ForEach visitor pattern
        size_t count = 0;
        m_scrollRegistry->ForEachScroll([&](const Scroll::InventoryScroll& invScroll) {
            ++count;
            ScrollCandidate candidate = ScrollCandidate::FromInventoryScroll(invScroll);

            // Stage 1g: baseRelevance removed (R8.3: ranked on the choice score)
            // Stage 1g: scroll preference multiplier removed

            out.push_back(std::move(candidate));
        });
        m_stats.scrollsScanned = count;
    }

    // =========================================================================
    // SOUL GEM GATHERING
    // =========================================================================

    void CandidateGenerator::GatherSoulGemCandidates(
        std::vector<CandidateVariant>& out,
        const State::PlayerActorState& /*player*/)
    {
        if (!m_itemRegistry) {
            logger::warn("[CandidateGenerator] GatherSoulGemCandidates: m_itemRegistry is null");
            return;
        }
        if (m_itemRegistry->IsLoading()) {
            logger::debug("[CandidateGenerator] GatherSoulGemCandidates: registry is loading, skipping");
            return;
        }

        if (!m_config.enableSoulGemRecharge) {
            return;
        }

        // Every FILLED gem, not the largest one.
        //
        // This used to call GetBestSoulGem() and emit exactly one candidate,
        // picked by capacity. That is a hard-coded preference sitting in front
        // of the one component whose job is preferences: a Petty gem was never
        // a candidate, so it could never be scored, equipped from a slot, or
        // rewarded, and the old learner could not discover that a player tops up
        // with small gems and saves the Grands. Every other candidate type is
        // gathered wholesale and ranked; gems were the exception.
        //
        // The urgent path is untouched and still decisive —
        // OverrideManager::FindSoulGem() makes its own single pick, because when
        // a weapon dies mid-fight the answer is "the biggest one, now", and
        // overcharging is the right trade there.
        //
        // Empty gems stay out: they cannot recharge anything, so surfacing one
        // is offering an action that does nothing.
        //
        // Cost is small — gems stack, so this is one candidate per filled TYPE
        // (Petty/Lesser/Common/…), not per gem.
        size_t gathered = 0;
        m_itemRegistry->ForEachItem([&](const Item::InventoryItem& item) {
            if (item.data.type != Item::ItemType::SoulGem) return;
            if (item.count <= 0 || !item.data.isFilled) return;

            ItemCandidate candidate = ItemCandidate::FromInventoryItem(item);
            candidate.sourceType = SourceType::SoulGem;
            // Filled instances, not stack size. FromInventoryItem takes the
            // whole count, which for gems includes the empty ones — a stack of
            // ten petty gems holding one soul looked abundant and dodged the
            // scarcity penalty in the old prior, while a lone filled gem took
            // it. Only the filled ones can be spent, so only they count.
            // Guarded: filledCount is 0 for the AlchemyItem-form mod gems that
            // never reach the ExtraSoul scan, and those reach here only when
            // isFilled is already true, so fall back to the stack count.
            if (item.data.filledCount > 0) {
                candidate.count = item.data.filledCount;
            }
            out.push_back(std::move(candidate));
            ++gathered;
        });
        m_stats.soulGemsScanned = gathered;
    }

    void CandidateGenerator::GatherApparelCandidates(
        std::vector<CandidateVariant>& out,
        const State::PlayerActorState& player,
        const Core::Gate::Inputs& gates)
    {
        const auto skillsInHand = gates.skillsInHand;
        // The engine's worn-armour slots do not show what a shield takes off.
        const bool leftHandBusy = player.leftHandWeapon != 0 || player.leftHandSpell != 0 || player.hasTorchEquipped ||
            player.hasTwoHandedEquipped || player.hasBowEquipped || player.hasCrossbowEquipped;

        if (!m_apparelRegistry) {
            logger::warn("[CandidateGenerator] GatherApparelCandidates: m_apparelRegistry is null");
            return;
        }
        if (m_apparelRegistry->IsLoading()) {
            logger::debug("[CandidateGenerator] GatherApparelCandidates: registry is loading, skipping");
            return;
        }

        // No context gate here, deliberately. Every other source is gathered
        // unconditionally and filtered downstream, and apparel follows the same
        // path: the no_workstation and skill_not_in_hand filters
        // (Core::Gate::GateGear) drop these away from a workstation and without
        // their skill in hand. Gating the GATHER on world.isLookingAtWorkstation
        // would be a second, redundant policy in a second place — and the pool is
        // tiny by construction (ApparelRegistry.h). What the gather decides is
        // whether a piece beats what is worn.
        //
        // CRAFT GEAR: WHAT IS ALREADY ON THE PLAYER, per body slot. A piece can only be
        // worth offering if wearing it would leave the player better off, and
        // for gear that occupies an OCCUPIED slot that means beating what is
        // there - putting it on takes the other one off.
        //
        // Without this the widget ping-ponged between two circlets: wearing the
        // +5%, it offered the +1% (unworn, so a candidate); equipping that
        // displaced the +5%, which was now unworn and outranked everything, so
        // it came straight back. Two of the three pieces in the pool traded one
        // head slot forever and a Fortify Alchemy RING - a free, strictly
        // additive upgrade sitting in an empty slot - never once surfaced.
        // Observed at an alchemy lab, 2026-09-18.
        //
        // Element-wise per craft rather than on the single strongest magnitude:
        // a worn Fortify Smithing ring must not block a Fortify Alchemy one.
        std::array<Apparel::CraftMagnitudes, Apparel::APPAREL_SLOT_COUNT> wornBySlot{};
        struct WornGear
        {
            uint32_t slots;
            float value;   // over the skills in hand
            bool station;  // for the craft of the station up
        };
        std::vector<WornGear> wornGear;
        m_apparelRegistry->ForEachApparel([&](const Apparel::InventoryApparel& apparel) {
            if (apparel.isEquipped || apparel.wornCopy) {
                wornGear.push_back({ apparel.data.bipedSlots, apparel.data.skills.Over(skillsInHand),
                    CraftsOf(apparel.data.magnitudes).Has(gates.station) });
            }
            if (!apparel.isEquipped) return;
            auto& worn = wornBySlot[static_cast<size_t>(apparel.data.slot)];
            for (size_t i = 1; i < Apparel::CRAFT_SKILL_COUNT; ++i) {
                const auto craft = static_cast<Apparel::CraftSkill>(i);
                worn.Set(craft, apparel.data.magnitudes.For(craft));
            }
        });

        size_t gathered = 0;
        m_apparelRegistry->ForEachApparel([&](const Apparel::InventoryApparel& apparel) {
            // Already worn — nothing to recommend, and no filter downstream
            // drops worn apparel: this skip is the drop.
            if (apparel.isEquipped) return;

            // Skill gear (0.24.64), by biped slots: worth more, with what is in
            // hand, than every worn piece it would take off. A worn copy under
            // this entry's own key counts as one. Not in hand: gathered all the
            // same, so the filter drops it with its reason.
            const auto skills = apparel.data.skills.Skills();
            float wornValue = 0.0f;
            bool overStationGear = false;
            for (const auto& w : wornGear) {
                if (!Core::SkillGear::Conflict(w.slots, apparel.data.bipedSlots)) continue;
                wornValue += w.value;
                overStationGear |= w.station;
            }
            const bool skillBeats = (skills & skillsInHand) != 0 &&
                Core::SkillGear::BeatsWorn(apparel.data.skills, skillsInHand, wornValue);
            const bool putBack = m_apparelRegistry->IsPutBackDue(apparel.data.formID, apparel.data.uniqueID);
            // Not due (the bow drawn again): gathered too, so that the filter's
            // reason frees a combat-locked key it holds.
            const bool putBackWaits = !putBack &&
                m_apparelRegistry->IsPutBack(apparel.data.formID, apparel.data.uniqueID);

            // Craft gear. Unknown and Other lump unrelated body slots under one value, so a
            // suppression there could hide a piece that conflicts with nothing.
            // Offer those and let the scorer rank them.
            const auto slot = apparel.data.slot;
            bool craftBeats = apparel.data.IsCraftRelevant();
            if (craftBeats && slot != Apparel::ApparelSlot::Unknown &&
                slot != Apparel::ApparelSlot::Other) {
                const auto& worn = wornBySlot[static_cast<size_t>(slot)];

                bool improves = false;
                for (size_t i = 1; i < Apparel::CRAFT_SKILL_COUNT && !improves; ++i) {
                    const auto craft = static_cast<Apparel::CraftSkill>(i);
                    improves = apparel.data.magnitudes.For(craft) > worn.For(craft);
                }
                craftBeats = improves;
            }

            const bool skillWaits = skills != 0 && (skills & skillsInHand) == 0;
            if (!craftBeats && !skillBeats && !skillWaits && !putBack && !putBackWaits) {
                // Per-item per-tick, so trace: the interesting event is the
                // slot staying empty, which the allocator already reports.
                logger::trace("[CandidateGenerator] {} suppressed - does not beat "
                    "what is worn on {}"sv,
                    apparel.data.name, Apparel::ApparelSlotToString(slot));
                return;
            }

            auto candidate = ApparelCandidate::FromInventoryApparel(apparel);
            candidate.craftBeatsWorn = craftBeats;
            candidate.skillBeatsWorn = skillBeats;
            candidate.putBack = putBack;
            candidate.putBackWaits = putBackWaits;
            candidate.overStationGear = overStationGear;
            candidate.takesLeftHand = Core::SkillGear::TakesLeftHand(apparel.data.bipedSlots, leftHandBusy);
            out.push_back(std::move(candidate));
            ++gathered;
        });
        m_stats.apparelScanned = gathered;
    }

    void CandidateGenerator::GatherTorchCandidates(
        std::vector<CandidateVariant>& out,
        const State::PlayerActorState& player)
    {
        if (!m_itemRegistry || m_itemRegistry->IsLoading()) {
            return;
        }

        // A torch goes in the left hand, which a two-handed weapon, a bow or a
        // crossbow also occupies: equipping one there unequips the weapon the
        // player is fighting with. Not offered then. A shield or a left-hand
        // spell is fair game -- trading one for a torch is ordinary Skyrim.
        if (player.hasTwoHandedEquipped || player.hasBowEquipped || player.hasCrossbowEquipped) {
            return;
        }

        // No context gate, as with apparel: the not_dark filter (R8.1; before,
        // a 0 context weight) drops torches unless it is dark.
        size_t gathered = 0;
        for (const auto& torch : m_itemRegistry->GetTorches()) {
            if (torch.count <= 0 || torch.name.empty()) continue;
            TorchCandidate candidate;
            candidate.formID = torch.formID;
            candidate.name = torch.name;
            candidate.count = torch.count;
            // A torch already in hand: nothing to recommend (the filter
            // visitor drops it as Reason::equipped).
            candidate.isEquipped = player.hasTorchEquipped &&
                                   player.equippedTorchFormID == torch.formID;
            out.push_back(candidate);
            ++gathered;
        }
        m_stats.torchesScanned = gathered;
    }

    // =========================================================================
    // RELEVANCE SCORING - REMOVED (Stage 1g)
    // =========================================================================
    // No relevance scoring here: candidates are ranked on the choice score (R8.3).
    // The old Compute*Relevance() methods have been removed.
    // baseRelevance is no longer set in Gather methods (the legacy context
    // weight, the D2 feature's floor input, lives in context/).

}  // namespace Huginn::Candidate
