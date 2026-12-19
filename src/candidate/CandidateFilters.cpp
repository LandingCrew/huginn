#include "CandidateFilters.h"
#include "effect/Facets.h"     // R11: the facets the filters read (core/CapFacets.h)
#include "core/Coverage.h"     // SummonLimitReached (0.23.46)
#include "core/RefreshPass.h"  // the refresh pass (R8.1)
#include "core/ResistPotions.h"  // 0.24.29: resist potions do not stack
#include "core/LockReach.h"      // 0.24.43: the least unlock item that opens the lock
#include "core/WeaponCoat.h"     // 0.24.71: a poison while the weapon carries another
#include "effect/EffectCatalog.h"
#include <algorithm>

namespace Huginn::Candidate
{
    // Epsilon for "nearly full" vital comparisons (avoids floating-point edge cases)
    static constexpr float FULL_VITAL_EPSILON = 0.01f;
    CandidateFilters::CandidateFilters(CooldownManager& cooldownMgr, const CandidateConfig& config)
        : m_cooldownMgr(cooldownMgr)
        , m_config(config)
    {
    }

    // =========================================================================
    // HARD GATES (R8.1, 0.23.55) -- the old engine's context zeros
    // =========================================================================
    // Map Phase 6 item 1. Each test is a Core::Gate predicate (core/HardGates.h)
    // on facts Context::HardGateInputs read from the state, the same facts
    // the legacy context rules raise the old weights by, so a gate drops what
    // the old context weight zeroed (its 0 arms; no_follower since R11 on the
    // catalog's TargetsOthers facet, not the classifier tag the weight reads:
    // core/HardGates.h) and what the Suppress skip in UtilityScorer used to
    // skip. Run in the visitor after full vitals and before the active-buff
    // filters.
    // =========================================================================
    namespace
    {
        using R = Core::Filter::Reason;

        // R11: `targetsOthers` is the effect catalog's TargetsOthers facet
        // (core/CapFacets.h), read once per candidate by RunVisitorFilters.
        // 0.24.29: `unlocks` and `unlockReach` are the catalog's Unlock facet
        // and reach (core/LockReach.h), read with the facets (a staff's only
        // while a lock is in the crosshair).
        template <class T>
        [[nodiscard]] std::optional<R> HardGate(const T& c, const Core::Gate::Inputs& g, bool targetsOthers,
                                                bool unlocks = false, int unlockReach = Core::Lock::kUnknownReach,
                                                bool healsHealth = false) noexcept
        {
            // A favourite under Suppress (IsFavoritedCandidate: the one test
            // Candidate::IsFavorited and the scorer read too).
            if (Core::Gate::FavoriteSuppressed(IsFavoritedCandidate(c), g.suppressFavorites))
                return R::favorite_suppressed;
            if constexpr (std::is_same_v<T, SpellCandidate> || std::is_same_v<T, ScrollCandidate>) {
                // 0.24.31: an ally in the crosshair (a summon or a thrall
                // counts, IsPlayerSide) is an ally near, follower or not.
                if (Core::Gate::NoFollower(targetsOthers, g.followerNear || g.allyInCrosshair))
                    return R::no_follower;
                if (Core::Gate::NotAtAlly(targetsOthers, g.allyInCrosshair, healsHealth, g.allyDown))
                    return R::no_ally_aimed;
            }
            if constexpr (std::is_same_v<T, SpellCandidate> || std::is_same_v<T, ScrollCandidate> ||
                          std::is_same_v<T, WeaponCandidate>) {
                if (Core::Lock::OutOfReach(unlocks, unlockReach, g.lockLevel))
                    return R::lock_out_of_reach;
            }
            if constexpr (std::is_same_v<T, ApparelCandidate>) {
                using Core::Gate::GearDrop;
                switch (Core::Gate::GateGear({ .crafts = CraftsOf(c.magnitudes), .craftBeatsWorn = c.craftBeatsWorn,
                                               .skills = c.skills, .skillBeatsWorn = c.skillBeatsWorn,
                                               .putBack = c.putBack, .putBackWaits = c.putBackWaits,
                                               .overStationGear = c.overStationGear,
                                               .takesLeftHand = c.takesLeftHand },
                                             g.station, g.skillsInHand)) {
                    case GearDrop::NoWorkstation: return R::no_workstation;
                    case GearDrop::SkillNotInHand: return R::skill_not_in_hand;
                    case GearDrop::None: break;
                }
            }
            else if constexpr (std::is_same_v<T, TorchCandidate>) {
                if (Core::Gate::NotDark(g.darknessApplies))
                    return R::not_dark;
            }
            return std::nullopt;
        }

        // R8.1 refresh pass: the block is in its last fRefreshPriorSec seconds.
        [[nodiscard]] bool Due(const State::PlayerActorState& player, Core::Refresh::Block b) noexcept
        {
            return Core::Refresh::IsDue(player.buffs.refreshDue, b);
        }
    }

    // =========================================================================
    // CONSOLIDATED VISITOR — single std::visit dispatch per candidate
    // Runs affordability, equipped, full vitals, the hard gates and active buff
    // checks. Returns early on the first failure.
    // =========================================================================
    std::optional<Core::Filter::Reason> CandidateFilters::RunVisitorFilters(
        const CandidateVariant& candidate,
        const State::PlayerActorState& player,
        float currentMagicka,
        const Core::Gate::Inputs& gates,
        Core::Facets::Subject& subject) const
    {
        const auto policy = m_config.uncastableSpellPolicy;
        const bool checkBuffs = m_config.filterActiveBuffs;
        const bool checkResists = m_config.filterRedundantResists;
        using B = Core::Refresh::Block;
        // R11: what the effect catalog says the candidate does (core/CapFacets.h),
        // in place of the old classifiers' tags and types. No catalog entry: no
        // facet, so no effect filter drops it (the affordability, equipped and
        // hard-gate tests still run). Looked up only for the arms that read
        // it (spell, item, scroll); the caller hands it on with the survivor.
        if (std::holds_alternative<SpellCandidate>(candidate) || std::holds_alternative<ItemCandidate>(candidate) ||
            std::holds_alternative<ScrollCandidate>(candidate)) {
            subject = Effect::SubjectOf(candidate);
        }
        const auto f = subject.facets;
        using F = Core::Facets::F;
        const bool isFood = subject.kind == Core::Effect::Kind::Food;

        // 0.23.46: each drop names its filter (Core::Filter::Reason) for the
        // selection log v3's `filtered_by`; which candidates are dropped is
        // unchanged except the summon test, which counts against the limit.
        // R8.1 (0.23.55): the hard gates drop what the old context weight
        // zeroed, and each active-buff filter lets its item through while the
        // buff that blocks it is due for its refresh (ActorBuffs::refreshDue).
        return std::visit([&](const auto& c) -> std::optional<R> {
            using T = std::decay_t<decltype(c)>;

            // =================================================================
            // SPELL
            // =================================================================
            if constexpr (std::is_same_v<T, SpellCandidate>) {
                // 1. Affordability
                if (currentMagicka < c.effectiveCost) {
                    logger::trace("Unaffordable spell {} (policy={}): {} [{:X}] cost={:.0f} magicka={:.0f}",
                        policy == UncastableSpellPolicy::Disallow ? "filtered" : "kept",
                        ToString(policy), c.name, c.formID, c.effectiveCost, currentMagicka);
                    if (policy == UncastableSpellPolicy::Disallow)
                        return R::affordability;
                }

                // 2. Equipped
                if (player.IsSpellEquipped(c.formID))
                    return R::equipped;

                // 3. Full Vitals -- the CASTER's, so not for a heal aimed at
                // someone else, nor one that works over time (an aura is cast
                // ahead of the hit).
                if (m_config.filterHealingWhenFull &&
                    f.Has(F::RestoreHealth) && !f.Has(F::TargetsOthers) && !f.Has(F::HealsOverTime) &&
                    player.vitals.health >= State::DefaultState::FULL_VITAL - FULL_VITAL_EPSILON)
                    return R::full_health;
                if (m_config.filterMagickaWhenFull &&
                    f.Has(F::RestoreMagicka) &&
                    player.vitals.magicka >= State::DefaultState::FULL_VITAL - FULL_VITAL_EPSILON)
                    return R::full_magicka;

                // 4. Hard gates (R8.1): a suppressed favourite, a spell for
                // someone else with no follower near; 0.24.29: an unlock spell
                // that cannot open the lock in the crosshair.
                if (const auto gate = HardGate(c, gates, f.Has(F::TargetsOthers), f.Has(F::Unlock), subject.unlockReach,
                                               f.Has(F::RestoreHealth))) return gate;

                // 5. Active Buff (R8.1: each passes in its buff's last seconds)
                if (checkBuffs) {
                    if (f.Has(F::Invisibility) && player.buffs.isInvisible &&
                        !Due(player, B::invisibility))
                        return R::invisibility;
                    if (f.Has(F::Muffle) && player.buffs.hasMuffle &&
                        !Due(player, B::muffle))
                        return R::muffle;
                    // An armour spell, not a ward: a ward's cap carries
                    // defense_armor too, and an Oakflesh running does not make
                    // a spell ward redundant. 0.24.31: nor one cast at someone
                    // else (Oakflesh on Target): the player's own buff is not
                    // theirs.
                    if (f.Has(F::ArmorBuff) && !f.Has(F::Ward) && !f.Has(F::TargetsOthers) &&
                        player.buffs.hasArmorBuff &&
                        !Due(player, B::armor))
                        return R::armor;
                    // A summon only once the player's summon LIMIT is reached
                    // (0.23.46). It hid every summon spell while any one was
                    // up, so under Twin Souls (limit 2) the second summon was
                    // never offered (doc 11, step 4). With the vanilla limit
                    // of 1 this is the old test exactly. R8.1: offered again
                    // once a summon is about to time out and free a place.
                    if (f.Has(F::Summon) &&
                        Core::Coverage::SummonLimitReached(player.buffs.summonCount, player.buffs.summonLimit) &&
                        !Due(player, B::summon_limit))
                        return R::summon_limit;
                    // Warming aura already running: do not offer it again.
                    // Warm FOOD stays: it restores cold outright.
                    if (f.Has(F::Warming) &&
                        player.buffs.hasWarmingEffect && !Due(player, B::warming))
                        return R::warming;
                }
                // 0.24.29: one of this spell's own resist effects runs: casting
                // it again only refreshes it (core/ResistPotions.h).
                if (checkResists && ResistCastRunning(c.formID, f, player.buffs.castResist))
                    return R::resist;

                return std::nullopt;
            }
            // =================================================================
            // ITEM (Potion, Food, SoulGem)
            // =================================================================
            else if constexpr (std::is_same_v<T, ItemCandidate>) {
                // 1. Affordability (count > 0)
                if (c.count <= 0)
                    return R::affordability;

                // 3. Full Vitals (skip for food and drink: the catalog's Food
                // kind, alcohol included)
                if (!isFood) {
                    if (m_config.filterHealingWhenFull &&
                        f.Has(F::RestoreHealth) &&
                        player.vitals.health >= State::DefaultState::FULL_VITAL - FULL_VITAL_EPSILON)
                        return R::full_health;
                    if (m_config.filterMagickaWhenFull &&
                        f.Has(F::RestoreMagicka) &&
                        player.vitals.magicka >= State::DefaultState::FULL_VITAL - FULL_VITAL_EPSILON)
                        return R::full_magicka;
                    if (m_config.filterStaminaWhenFull &&
                        f.Has(F::RestoreStamina) &&
                        player.vitals.stamina >= State::DefaultState::FULL_VITAL - FULL_VITAL_EPSILON)
                        return R::full_stamina;
                }

                // 4. Hard gates: none applies to an item.

                // 5. Active Buff. Not the resist check for food/alcohol: it
                // is eaten for hunger, and a stew's side resist (LoreRim) let
                // a poison-immunity necklace strip every stew from the list.
                // 0.24.29: nor a resist potion while a potion's resist to its
                // element runs, whatever the total: they do not stack.
                if (checkResists && !isFood && Core::ResistPotions::Blocked(f, player.buffs.potionResist))
                    return R::resist;
                if (checkBuffs) {
                    // 0.24.71: a poison while the weapon it would go on
                    // carries another (core/WeaponCoat.h); the coat's own
                    // poison stays for the reapply. The catalog's kind, as
                    // the PoisonsAny slot class reads it (a form the catalog
                    // lacks reads its source type's kind, never Poison).
                    if (subject.kind == Core::Effect::Kind::Poison &&
                        Core::WeaponCoat::OtherThanCoat(c.formID, player.weaponCoat))
                        return R::weapon_poisoned;
                    if (f.Has(F::Waterbreathing) && player.buffs.hasWaterBreathing &&
                        !Due(player, B::waterbreathing))
                        return R::waterbreathing;
                    if (f.Has(F::Invisibility) && player.buffs.isInvisible &&
                        !Due(player, B::invisibility))
                        return R::invisibility;
                }

                return std::nullopt;
            }
            // =================================================================
            // SCROLL
            // =================================================================
            else if constexpr (std::is_same_v<T, ScrollCandidate>) {
                // 1. Affordability (count > 0)
                if (c.count <= 0)
                    return R::affordability;

                // 3. Full Vitals (as for spells: not for others, not over time)
                if (m_config.filterHealingWhenFull &&
                    f.Has(F::RestoreHealth) && !f.Has(F::TargetsOthers) && !f.Has(F::HealsOverTime) &&
                    player.vitals.health >= State::DefaultState::FULL_VITAL - FULL_VITAL_EPSILON)
                    return R::full_health;

                // 4. Hard gates (R8.1): a scroll for someone else, no follower near;
                // 0.24.29: an unlock scroll that cannot open the lock in the crosshair.
                if (const auto gate = HardGate(c, gates, f.Has(F::TargetsOthers), f.Has(F::Unlock), subject.unlockReach,
                                               f.Has(F::RestoreHealth))) return gate;

                // 5. Active Buff
                if (checkBuffs) {
                    if (f.Has(F::Invisibility) && player.buffs.isInvisible &&
                        !Due(player, B::invisibility))
                        return R::invisibility;
                    if (f.Has(F::Muffle) && player.buffs.hasMuffle &&
                        !Due(player, B::muffle))
                        return R::muffle;
                }

                return std::nullopt;
            }
            // =================================================================
            // AMMO
            // =================================================================
            else if constexpr (std::is_same_v<T, AmmoCandidate>) {
                if (c.count <= 0) return R::affordability;
                if (c.isEquipped) return R::equipped;
                return std::nullopt;
            }
            // =================================================================
            // WEAPON
            // =================================================================
            else if constexpr (std::is_same_v<T, WeaponCandidate>) {
                // Weapons pass the other visitor filters (equipped-skip is
                // per-slot in SlotAllocator); a suppressed favourite is gated,
                // and (0.24.29) an Open Lock staff or wand short of the lock in
                // the crosshair (LoreRim has them at all five levels). The
                // catalog is asked only while a lock is in the crosshair.
                bool unlocks = false;
                int reach = Core::Lock::kUnknownReach;
                if (gates.lockLevel != Core::Lock::kNoLock && c.type == Weapon::WeaponType::Staff) {
                    const auto staff = Effect::FacetsOfForm(c.formID);
                    if (staff.known) {
                        unlocks = staff.facets.Has(F::Unlock);
                        reach = staff.unlockReach;
                    }
                }
                return HardGate(c, gates, false, unlocks, reach);
            }
            // =================================================================
            // TORCH
            // =================================================================
            else if constexpr (std::is_same_v<T, TorchCandidate>) {
                if (c.count <= 0) return R::affordability;
                if (c.isEquipped) return R::equipped;
                // R8.1: no torch while darkness does not apply.
                return HardGate(c, gates, false);
            }
            // =================================================================
            // APPAREL (R8.1: no arm before; the gather skips worn pieces)
            // =================================================================
            else if constexpr (std::is_same_v<T, ApparelCandidate>) {
                // No station up for any craft the piece fortifies, and
                // (0.24.64) no skill it fortifies in hand.
                return HardGate(c, gates, false);
            }
            else {
                static_assert(always_false_v<T>, "Unhandled CandidateVariant alternative in RunVisitorFilters");
            }
        }, candidate);
    }

    // =========================================================================
    // BATCH FILTER APPLICATION
    // =========================================================================
    void CandidateFilters::ApplyAllFilters(
        std::vector<CandidateVariant>& gatherBuffer,
        std::vector<CandidateVariant>& output,
        const State::PlayerActorState& player,
        float currentMagicka,
        const Core::Gate::Inputs& gates,
        FilterStats& stats,
        std::span<const RE::FormID> heldIDs,
        std::vector<CandidateVariant>* heldAside,
        std::vector<Core::Filter::Dropped>* dropped,
        std::vector<Core::Facets::Subject>* subjects)
    {
        stats.Reset();
        if (dropped) dropped->clear();
        if (subjects) subjects->clear();
        // 0.23.46: every drop, with its reason, for the selection log v3 only.
        const auto recordDrop = [dropped](const CandidateVariant& c, Core::Filter::Reason reason) {
            if (!dropped) return;
            const auto& base = GetBase(c);
            dropped->push_back(Core::Filter::Dropped{ base.formID, base.uniqueID, reason });
        };
        stats.inputCount = gatherBuffer.size();

        // Safety: Validate vector integrity before filtering.
        // External heap corruption (e.g., from engine bugs on BSJobs threads) can
        // stomp on vector internals. Bail out early if the vector looks corrupted.
        if (gatherBuffer.size() > gatherBuffer.capacity() || gatherBuffer.capacity() > 100000) {
            logger::error("[CandidateFilters] Vector integrity check failed: size={}, capacity={} - skipping filters",
                gatherBuffer.size(), gatherBuffer.capacity());
            gatherBuffer.clear();
            stats.outputCount = 0;
            return;
        }

        // Prepare output vector and dedup set
        output.clear();
        output.reserve(gatherBuffer.size());
        m_deduplicationSet.clear();

        // Snapshot active cooldowns once (avoids per-candidate shared_lock acquisition)
        const auto activeCooldowns = m_cooldownMgr.GetActiveCooldownKeys();

        // 0.24.29: sResistPotionPick = Greedy -- the strongest resist potion
        // per element among those that pass every other filter
        // (core/ResistPotions.h WeakerAmong); the weaker ones drop as
        // resist_weaker. Review of PR #254: the best was read BEFORE the
        // pass, so a strongest potion that a later filter dropped
        // (favourite-suppressed, or blocked by a running potion of another of
        // its elements) still dropped every weaker one, and no potion of the
        // element was offered. Now the pass only notes its survivors (by
        // index, with each resist potion's strengths, read once), the pick
        // runs over them, and the survivors move into output after it, in
        // their order.
        const bool greedyResist = m_config.filterRedundantResists &&
                                  m_config.resistPotionPick == ResistPotionPick::Greedy;
        // 0.24.43: with a lock in the crosshair, the least unlock item of each
        // kind that opens it (core/LockReach.h OverreachingAmong); the others
        // drop as unlock_overreach. Over the survivors, as the resist pick.
        const bool leastUnlock = Core::Lock::Pickable(gates.lockLevel);
        const bool deferred = greedyResist || leastUnlock;
        struct Kept
        {
            size_t index = 0;                 ///< into gatherBuffer
            Core::Facets::Subject subject;
            size_t resist = SIZE_MAX;         ///< into keptResist; SIZE_MAX: not a resist potion
            size_t unlock = SIZE_MAX;         ///< into keptUnlock; SIZE_MAX: not an unlock item
        };
        std::vector<Kept> kept;
        std::vector<Core::ResistPotions::Strengths> keptResist;
        std::vector<Core::Lock::UnlockItem> keptUnlock;
        if (deferred) kept.reserve(gatherBuffer.size());
        // A candidate as an unlock item for the least-unlock pick: an unlock
        // spell or scroll, or an Open Lock staff with the charge for one cast
        // (0.24.45: an empty Novice staff dropped a charged Adept one,
        // core/LockReach.h StaffCanCast). Nothing for anything else.
        const auto unlockItemOf = [](const CandidateVariant& c,
                                     const Core::Facets::Subject& subject) -> std::optional<Core::Lock::UnlockItem> {
            using F = Core::Facets::F;
            if (std::holds_alternative<SpellCandidate>(c) || std::holds_alternative<ScrollCandidate>(c)) {
                if (subject.facets.Has(F::Unlock))
                    return Core::Lock::UnlockItem{ std::holds_alternative<SpellCandidate>(c) ? 0 : 1, subject.unlockReach };
            } else if (const auto* w = std::get_if<WeaponCandidate>(&c); w && w->type == Weapon::WeaponType::Staff) {
                if (const auto staff = Effect::FacetsOfForm(w->formID); staff.known && staff.facets.Has(F::Unlock) &&
                    Core::Lock::StaffCanCast(w->currentCharge, w->maxCharge, staff.chargeCost))
                    return Core::Lock::UnlockItem{ 2, staff.unlockReach };
            }
            return std::nullopt;
        };

        // Single forward pass: filter + dedup, moving survivors into output
        // (under the greedy pick, after it). Each candidate is moved at most
        // once (into output). No in-place erase_if means no variant
        // move-assignment chains that trigger string proxy swaps on freed
        // memory.
        size_t weaponsBefore = 0;
        size_t weaponsFilteredByEquipped = 0;
        size_t weaponsFilteredByAffordability = 0;
        size_t weaponsFilteredByCooldown = 0;
        size_t weaponsFilteredByFullVitals = 0;
        size_t weaponsFilteredByActiveBuff = 0;
        size_t weaponsFilteredByHardGate = 0;
        size_t weaponsDeduplicated = 0;
        size_t weaponsPassed = 0;

        for (auto& c : gatherBuffer) {
            const bool isWeapon = std::holds_alternative<WeaponCandidate>(c);
            if (isWeapon) ++weaponsBefore;

            // 1-5. Consolidated visitor: affordability, equipped, full vitals,
            //       the hard gates, active buff. One std::visit dispatch.
            Core::Facets::Subject subject;   // the visitor's catalog lookup, kept with a survivor
            {
                using R = Core::Filter::Reason;
                const auto result = RunVisitorFilters(c, player, currentMagicka, gates, subject);
                if (result) {
                    recordDrop(c, *result);   // before the hold's aside list may move it
                    // A Remembrance hold's own item, set aside rather than
                    // dropped: the hold shows what the player took off even
                    // at 13 magicka, where the key otherwise blinked to a
                    // potion until magicka ticked back (2026-09-30). Aside, not
                    // passed, so the ranking can never put it on ANOTHER key.
                    // R8.1: a hard gate's item too -- a torch taken off in
                    // daylight, a ring away from the forge. Until 0.23.55 those
                    // passed the filters (the context weight dropped them in
                    // the scorer), so the hold could still find them.
                    const auto setAsideForHold = [&] {
                        if (heldAside && std::ranges::find(heldIDs, GetBase(c).formID) != heldIDs.end()) {
                            heldAside->push_back(std::move(c));
                        }
                    };
                    switch (*result) {
                        case R::affordability:
                            ++stats.filteredByAffordability;
                            if (isWeapon) ++weaponsFilteredByAffordability;
                            setAsideForHold();
                            break;
                        case R::favorite_suppressed:
                            // 0.24.55: a favourite under Suppress counts for the
                            // least that opens the lock, as an unlock spell in
                            // hand does (below): the player reaches it through
                            // the favourites, so a Suppressed favourite Open
                            // Novice Lock let Open Apprentice Lock take a key at
                            // a Novice lock. Only an entry that sets the lowest.
                            if (leastUnlock) {
                                if (const auto u = unlockItemOf(c, subject)) keptUnlock.push_back(*u);
                            }
                            [[fallthrough]];
                        case R::no_follower:
                        case R::no_workstation:
                        case R::skill_not_in_hand:
                        case R::not_dark:
                            ++stats.filteredByHardGate;
                            if (isWeapon) ++weaponsFilteredByHardGate;
                            // Not while on cooldown: 0.23.54 dropped such an
                            // item at the cooldown stage, so the hold never saw
                            // it. A torch taken off in daylight within its
                            // cooldown now reads as in the dark, where the
                            // same torch drops at the cooldown stage below.
                            {
                                const auto& gated = GetBase(c);
                                if (!activeCooldowns.contains(CooldownManager::MakeKey(gated.formID, gated.sourceType)))
                                    setAsideForHold();
                            }
                            break;
                        case R::lock_out_of_reach:
                            // 0.24.29: a hard gate, but never set aside for the
                            // hold: a held key showing an Open Lock spell that
                            // cannot open the lock in the crosshair is the bug
                            // this gate fixes.
                            ++stats.filteredByHardGate;
                            if (isWeapon) ++weaponsFilteredByHardGate;
                            break;
                        case R::equipped:
                            ++stats.filteredByEquipped;
                            if (isWeapon) ++weaponsFilteredByEquipped;
                            // 0.24.43: an unlock spell in hand counts for the
                            // least that opens the lock. Dropped here, it let the
                            // next one up take a key the moment the least was
                            // equipped (2026-11-29 20:32:40: Open Novice Lock
                            // pressed at a Novice lock, Open Apprentice Lock in).
                            // A staff is never dropped as equipped, so it counts
                            // as a survivor (or at the cooldown drop below).
                            if (leastUnlock) {
                                if (const auto u = unlockItemOf(c, subject)) keptUnlock.push_back(*u);
                            }
                            break;
                        case R::full_health:
                        case R::full_magicka:
                        case R::full_stamina:
                            ++stats.filteredByFullVitals;
                            if (isWeapon) ++weaponsFilteredByFullVitals;
                            break;
                        default:   // the active-buff filters (Core::Filter::IsActiveBuff), and
                                   // weapon_poisoned (0.24.71), which runs with them
                            ++stats.filteredByActiveBuff;
                            if (isWeapon) ++weaponsFilteredByActiveBuff;
                            break;
                    }
                    continue;
                }
            }

            // 5. Cooldown (uses pre-snapshotted set — no lock per candidate)
            {
                const auto& base = GetBase(c);
                if (activeCooldowns.contains(CooldownManager::MakeKey(base.formID, base.sourceType))) {
                    logger::trace("Cooldown filtered: {} [{:X}]", base.name, base.formID);
                    recordDrop(c, Core::Filter::Reason::cooldown);
                    ++stats.filteredByCooldown;
                    if (isWeapon) ++weaponsFilteredByCooldown;
                    // 0.24.55 (/code-review #277): an unlock item on cooldown
                    // counts for the least that opens the lock, as one in hand
                    // or a Suppressed favourite does. Dropped here, the next one
                    // up took a key for the cooldown: one of several Open Novice
                    // Lock scrolls read at a Novice lock let Open Apprentice Lock
                    // in, and so did an Open Lock staff equipped through Wheeler
                    // (a staff is never dropped as equipped, but its equip starts
                    // a cooldown).
                    if (leastUnlock) {
                        if (const auto u = unlockItemOf(c, subject)) keptUnlock.push_back(*u);
                    }
                    continue;
                }
            }

            // 6. Deduplication (inline — avoids a second erase_if pass)
            const auto& base = GetBase(c);
            const uint64_t key = base.GetDeduplicationKey();
            auto [iter, inserted] = m_deduplicationSet.insert(key);
            if (!inserted) {
                recordDrop(c, Core::Filter::Reason::duplicate);
                ++stats.filteredByDuplication;
                if (isWeapon) ++weaponsDeduplicated;
                // Trace, not warn: a duplicate is a normal outcome, and this
                // fires per candidate per tick. The per-pass count is already
                // reported as "{} dupe" in PrintStats.
                logger::trace("[Dedup] COLLISION: '{}' formID={:08X} sourceType={} key={:016X} isWeapon={}",
                    base.name, base.formID, static_cast<int>(base.sourceType), key, isWeapon);
                continue;
            }

            // Passed all filters — move into output (single move per survivor)
            if (isWeapon) ++weaponsPassed;
            if (deferred) {
                // 7. Held for the greedy resist pick and the least unlock below.
                Kept k{ static_cast<size_t>(&c - gatherBuffer.data()), subject };
                if (const auto* item = std::get_if<ItemCandidate>(&c); item && greedyResist) {
                    if (const auto s = ResistPotionStrengths(item->formID)) {
                        k.resist = keptResist.size();
                        keptResist.push_back(*s);
                    }
                }
                if (leastUnlock) {
                    if (const auto u = unlockItemOf(c, subject)) {
                        k.unlock = keptUnlock.size();
                        keptUnlock.push_back(*u);
                    }
                }
                kept.push_back(std::move(k));
                continue;
            }
            output.push_back(std::move(c));
            if (subjects) subjects->push_back(subject);
        }

        // 7. 0.24.29: a resist potion weaker than another of its element that
        // passed (resist_weaker); 0.24.43: an unlock item past the least of its
        // kind that opens the lock (unlock_overreach); the rest move into
        // output in pass order.
        if (deferred) {
            const auto weaker = Core::ResistPotions::WeakerAmong(keptResist);
            const auto overreach = Core::Lock::OverreachingAmong(keptUnlock, gates.lockLevel);
            for (auto& k : kept) {
                auto& c = gatherBuffer[k.index];
                if (k.resist != SIZE_MAX && weaker[k.resist]) {
                    recordDrop(c, Core::Filter::Reason::resist_weaker);
                    ++stats.filteredByResistPick;
                    continue;
                }
                if (k.unlock != SIZE_MAX && overreach[k.unlock]) {
                    recordDrop(c, Core::Filter::Reason::unlock_overreach);
                    ++stats.filteredByUnlockPick;
                    continue;
                }
                output.push_back(std::move(c));
                if (subjects) subjects->push_back(std::move(k.subject));
            }
        }

        // Limit output size if configured
        if (m_config.maxCandidatesAfterFilter > 0 &&
            output.size() > m_config.maxCandidatesAfterFilter) {
            size_t beforeTrunc = output.size();
            for (size_t i = m_config.maxCandidatesAfterFilter; i < output.size(); ++i) {
                recordDrop(output[i], Core::Filter::Reason::truncated);
            }
            output.resize(m_config.maxCandidatesAfterFilter);
            if (subjects) subjects->resize(output.size());
            // Recount weapons only if truncation happened (rare path)
            size_t weaponsAfter = 0;
            for (const auto& c : output) {
                if (std::holds_alternative<WeaponCandidate>(c)) ++weaponsAfter;
            }
            weaponsPassed = weaponsAfter;
            logger::warn("[CandidateFilters] Truncation dropped {} candidates ({} -> {}, limit={})",
                beforeTrunc - m_config.maxCandidatesAfterFilter, beforeTrunc, m_config.maxCandidatesAfterFilter, m_config.maxCandidatesAfterFilter);
        }

        stats.outputCount = output.size();

        // Log cooldown stats (only when count changes)
        static size_t lastCooldownFiltered = 0;
        if (stats.filteredByCooldown != lastCooldownFiltered) {
            logger::debug("[CandidateFilters] Cooldowns: {} filtered ({} active cooldowns)",
                stats.filteredByCooldown, activeCooldowns.size());
            lastCooldownFiltered = stats.filteredByCooldown;
        }

        // Log affordability stats (only when counts change)
        static size_t lastAffordFiltered = 0, lastInput = 0;
        if (stats.filteredByAffordability != lastAffordFiltered || stats.inputCount != lastInput) {
            logger::debug("[CandidateFilters] Affordability: {}/{} spells filtered (policy={}, magicka={:.0f})",
                stats.filteredByAffordability, stats.inputCount,
                ToString(m_config.uncastableSpellPolicy), currentMagicka);
            lastAffordFiltered = stats.filteredByAffordability;
            lastInput = stats.inputCount;
        }

        // Log weapon filter stats (only when count changes)
        static size_t lastWpnBefore = 0, lastWpnAfter = 0;
        if (weaponsBefore != lastWpnBefore || weaponsPassed != lastWpnAfter) {
            logger::info("[CandidateFilters] Weapons: {} in -> {} out "
                "(afford={}, equip={}, cool={}, vital={}, buff={}, gate={}, dedup={})",
                weaponsBefore, weaponsPassed,
                weaponsFilteredByAffordability, weaponsFilteredByEquipped,
                weaponsFilteredByCooldown, weaponsFilteredByFullVitals,
                weaponsFilteredByActiveBuff, weaponsFilteredByHardGate, weaponsDeduplicated);
            lastWpnBefore = weaponsBefore;
            lastWpnAfter = weaponsPassed;
        }
    }

    // 0.24.29: a resist potion's strength per element (cap(i)'s resist_*
    // columns, graded by magnitude); nullopt for anything else (food, a
    // poison, a form the catalog does not map).
    std::optional<Core::ResistPotions::Strengths> CandidateFilters::ResistPotionStrengths(RE::FormID formID)
    {
        auto& catalog = Effect::EffectCatalog::GetSingleton();
        if (!catalog.Ready() || formID == 0) return std::nullopt;
        const auto* entry = catalog.FindOrMapId(formID);
        if (!entry || entry->kind != Core::Effect::Kind::Potion) return std::nullopt;
        if (!Core::Facets::ResistJudgeable(Core::Facets::FromCap(entry->cap, entry->kind))) return std::nullopt;
        using C = Core::Effect::Col;
        const Core::ResistPotions::Strengths s{
            Core::Effect::Get(entry->cap, C::resist_fire), Core::Effect::Get(entry->cap, C::resist_frost),
            Core::Effect::Get(entry->cap, C::resist_shock), Core::Effect::Get(entry->cap, C::resist_poison),
            Core::Effect::Get(entry->cap, C::resist_magic) };
        if (!Core::ResistPotions::Any(s)) return std::nullopt;
        return s;
    }

    // =========================================================================
    // HELPER: A RESIST SPELL ALREADY RUNNING
    // =========================================================================
    // 0.24.29: a resist spell one of whose own resist effects runs on the
    // player (ActorBuffs::castResist): casting it again only refreshes it. A
    // hostile or damaging spell is never judged by its resistance
    // (Core::Facets::ResistJudgeable): LoreRim's elemental cloaks carry a
    // resist rider for the opposite element.
    bool CandidateFilters::ResistCastRunning(RE::FormID formID, Core::Facets::Set facets,
        const Core::ResistPotions::CastEffects& running)
    {
        if (!Core::Facets::ResistJudgeable(facets)) return false;
        if (running.n == 0) return false;
        const auto* item = RE::TESForm::LookupByID<RE::MagicItem>(formID);
        if (!item) return false;
        std::array<std::uint32_t, Core::ResistPotions::CastEffects::kMax> own{};
        std::size_t n = 0;
        for (const auto* e : item->effects) {
            if (!e || !e->baseEffect || n >= own.size()) continue;
            switch (e->baseEffect->data.primaryAV) {
                case RE::ActorValue::kResistFire:
                case RE::ActorValue::kResistFrost:
                case RE::ActorValue::kResistShock:
                case RE::ActorValue::kPoisonResist:
                case RE::ActorValue::kResistMagic:
                    own[n++] = e->baseEffect->GetFormID();
                    break;
                default:
                    break;
            }
        }
        return Core::ResistPotions::CastBlocked(std::span<const std::uint32_t>(own.data(), n), running);
    }

}  // namespace Huginn::Candidate
