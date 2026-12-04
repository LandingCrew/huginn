#include "SelectionLogV3.h"

#include "Globals.h"
#include "FeatureBanditLearner.h"
#include "UsageMemory.h"
#include "PipelineStateCache.h"
#include "PlayerInputGate.h"
#include "Profiling.h"
#include "SelectionTracker.h"
#include "TestHarness.h"
#include "UtilityScorer.h"
#include "ChoiceLearner.h"
#include "ChoiceShadow.h"
#include "ChoiceSubscriber.h"
#include "core/Coverage.h"
#include "core/CrossFeatures.h"
#include "core/FilterReason.h"
#include "core/LapHoldInputs.h"
#include "core/NeedEpisodes.h"
#include "core/ReachLog.h"        // IsMenuVia: the [Soak] shadow tally's reach-ins (0.24.17)
#include "core/ShadowCompare.h"   // the [Soak] shadow tally (0.24.17)
#include "telemetry/SoakMetrics.h"
#include "effect/CrossFeatures.h"
#include "effect/EffectCatalog.h"
#include "needs/NeedMonitor.h"
#include "needs/NeedSettings.h"
#include "state/StateManager.h"
#include "update/UpdateHandler.h"
#include "util/ExtraListStability.h"
#include "util/InventoryUtil.h"

#include <array>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <format>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <unordered_set>

namespace Huginn::Learning::SelectionLogV3
{
    namespace
    {
        using namespace Core::DecisionLog;
        using Clock = std::chrono::steady_clock;
        namespace DL = Core::DecisionLog;

        constexpr auto kFileName = "Huginn_Selections_v3.jsonl";
        constexpr auto kTestFileName = "Huginn_Selections_v3_test.jsonl";   // test mode: never the player's data
        constexpr std::uintmax_t kRotateBytes = 64ull * 1024 * 1024;
        constexpr size_t kMaxQueued = 1024;
        // The held set is re-read for every press (the state right then), and
        // otherwise only when the player's inventory or equipment changed
        // (TESContainerChangedEvent / TESEquipEvent) or it is older than this
        // (charges drain without an event).
        constexpr double kHeldCacheSec = 5.0;
        constexpr size_t kInstanceCacheMax = 512;
        // preEquipped: the equipped state from the newest tick at least this
        // long before the press (a Huginn key's hand swap can wait a frame or
        // two before its callback; an outside equip's event follows at once).
        constexpr double kPreEquippedLeadSec = 0.25;

        double Sec(Clock::time_point t)
        {
            return std::chrono::duration<double>(t.time_since_epoch()).count();
        }

        std::string NowUtc()
        {
            return std::format("{:%F %T}", std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()));
        }

        std::string FormName(RE::FormID formID)
        {
            const auto* form = RE::TESForm::LookupByID(formID);
            const char* name = form ? form->GetName() : nullptr;
            return (name && *name) ? name : "?";
        }

        void SetCross(Row& r, const Effect::RuntimeFeatures& f)
        {
            r.cross[static_cast<size_t>(Cross::overshoot_health)] = f.overshootHealth;
            r.cross[static_cast<size_t>(Cross::overshoot_magicka)] = f.overshootMagicka;
            r.cross[static_cast<size_t>(Cross::overshoot_stamina)] = f.overshootStamina;
            r.cross[static_cast<size_t>(Cross::weapon_charge)] = f.weaponCharge;
            r.cross[static_cast<size_t>(Cross::stack_count)] = f.stackCount;
            r.cross[static_cast<size_t>(Cross::ammo_matches_launcher)] = f.ammoMatchesLauncher;
            r.cross[static_cast<size_t>(Cross::school_fortified)] = f.schoolFortified;
        }

        /// A row a context or decision keeps owns a copy of any cap(i) that
        /// does not live for the process. A held entry (the held grading,
        /// 0.24.30) is freed a while after a later grading replaces it
        /// (EffectCatalog::RetireLocked: two gradings and 60 s), but a context
        /// is written when its decision is -- a menu's at the pick, an
        /// episode's at its end, minutes later -- and the encoder takes a cap
        /// without an owner for the catalog's, keyed by its address. 0.24.52:
        /// a context kept past two gradings read a freed cap on the writer
        /// thread and took the game down (2026-12-03, DecisionLog CapId).
        void OwnTransientCap(Row& r, const Effect::EffectCatalog& catalog)
        {
            if (!r.cap || r.capOwner || catalog.LivesForProcess(r.form, r.cap)) return;
            auto owned = std::make_shared<const Core::Effect::Cap>(*r.cap);
            r.cap = owned.get();
            r.capOwner = std::move(owned);
        }

        // 0.23.46: the two per-row annotations doc 11 step 3 asks for, set
        // when a context is taken (never per tick):
        //   fb       the filter that dropped a row that is not eligible
        //            (core/FilterReason.h), from the same pipeline run as the
        //            eligible flags;
        //   covered  how much of the row's effect is already active on the
        //            player (core/Coverage.h), with `cr` the remaining
        //            seconds of the effect that gave it.
        // 0.23.53: the run's score parts of a filter drop, matched as
        // Core::Filter::Find matches the reason (exact stack, then the form
        // where either side has no unique ID).
        const Core::DecisionLog::OldScore* FindDropped(const std::vector<PipelineStateCache::EligibleRow>& dropped,
                                                       RE::FormID form, uint16_t uid)
        {
            const PipelineStateCache::EligibleRow* loose = nullptr;
            for (const auto& d : dropped) {
                if (d.formID != form) continue;
                if (d.uniqueID == uid) return &d.old;
                if (!loose && (d.uniqueID == 0 || uid == 0)) loose = &d;
            }
            return loose ? &loose->old : nullptr;
        }

        void Annotate(Row& r, const Core::Coverage::Active* coverage, const std::vector<Core::Filter::Dropped>& filtered,
                      const std::vector<PipelineStateCache::EligibleRow>& dropped, float refreshPriorSec)
        {
            if (!(r.flags & Flag::Eligible)) {
                if (const auto reason = Core::Filter::Find(filtered, r.form, r.uid)) {
                    r.filteredBy = static_cast<uint8_t>(*reason);
                    if (const auto* o = FindDropped(dropped, r.form, r.uid)) {
                        r.old = *o;
                        r.old.floor = Core::DecisionLog::kNoFloor;   // not eligible: no floor
                        // A candidate the old engine read as favourited, as an
                        // eligible row's bit is set from e.old.favorite.
                        if (o->favorite) r.flags |= Flag::Favorite;
                    }
                }
            }
            if (coverage && r.cap) {
                // R8.1: left(r) centred at [Scoring] fRefreshPriorSec, the
                // window the active-buff filters' refresh pass uses -- the
                // context's snapshot of it (Context::refreshPriorSec).
                const auto c = Core::Coverage::Covered(*r.cap, *coverage, refreshPriorSec);
                r.cross[static_cast<size_t>(Cross::covered)] = c.value;
                r.coveredSec = c.value > 0.0f ? c.remaining : kNone;
            }
        }

        // =====================================================================
        // HELD ITEMS -- the inventory and known spells the catalog describes
        // =====================================================================
        struct HeldItem
        {
            RE::FormID form = 0;
            uint16_t uid = 0;
            int32_t count = 0;
            bool equipped = false;
            float chargeFraction = 0.0f;   // enchanted weapons: current / max
            bool hasCharge = false;
            // 0.23.53: in the favourites (an item's ExtraHotkey, a spell in
            // MagicFavorites) and the vanilla hotkey bound to it (0-7), else -1.
            bool favorite = false;
            int8_t hotkey = Core::DecisionLog::kNoHotkey;
            const Effect::CatalogEntry* entry = nullptr;
            std::shared_ptr<const Effect::CatalogEntry> instance;   // tempered / player-enchanted
        };

        // Set from kPreLoadGame until the load's systems are initialized (which
        // stamps the post-load window first). Util::IsExtraListStable measures
        // from the last kPostLoadGame stamp, so on its own it reads "stable"
        // while a load is under way -- the window in which a player equip event
        // could reach CaptureForPress. Local to the v3 log on purpose: the
        // registries share that util, and gating them through the load is a
        // change to the old engine.
        std::atomic<bool> g_loadInProgress{ false };

        /// May inventory extra data be read now? Not during a load, nor in the
        /// window after it (Util::IsExtraListStable).
        bool ExtraListsReadable()
        {
            return !g_loadInProgress.load(std::memory_order_acquire) && Util::IsExtraListStable();
        }

        struct HeldSet
        {
            std::vector<HeldItem> items;
            bool full = false;   // extra data read (Util::IsExtraListStable at the read)
        };

        // What makes an instance differ from its base form.
        struct InstanceKey
        {
            RE::FormID form = 0;
            int32_t temperMilli = 1000;
            RE::FormID enchantment = 0;
            bool operator==(const InstanceKey&) const = default;
        };
        struct InstanceKeyHash
        {
            size_t operator()(const InstanceKey& k) const noexcept
            {
                return std::hash<uint64_t>{}((static_cast<uint64_t>(k.form) << 32) ^ k.enchantment ^
                                             (static_cast<uint64_t>(static_cast<uint32_t>(k.temperMilli)) << 13));
            }
        };

        std::mutex g_heldMutex;
        std::shared_ptr<const HeldSet> g_held;
        double g_heldAt = -1e300;
        // Per-instance caps by what sets the stack apart. Cleared on every load
        // (Reset): a player enchantment is a dynamic FF form, and its ID means
        // another enchantment in another save.
        std::unordered_map<InstanceKey, std::shared_ptr<const Effect::CatalogEntry>, InstanceKeyHash> g_instances;
        // 0.24.30: an instance is graded among what the player has; a new
        // held grading makes the cached ones stale (EffectCatalog::GradingEpoch).
        std::uint64_t g_instancesEpoch = 0;

        // Call only when ExtraListsReadable(): reads the list's extra data.
        std::shared_ptr<const Effect::CatalogEntry> InstanceFor(const Effect::EffectCatalog& catalog,
                                                                RE::TESBoundObject* obj, RE::ExtraDataList* xl)
        {
            // Only a stack the base form does not describe: tempered (weapons)
            // or carrying a player enchantment. InstanceEntry runs the mapper, so
            // the result is cached by what makes the stack differ.
            float temper = 1.0f;
            if (obj->Is(RE::FormType::Weapon)) {
                if (const auto* h = xl->GetByType<RE::ExtraHealth>(); h && h->health > 0.0f) temper = h->health;
            }
            const auto* xe = xl->GetByType<RE::ExtraEnchantment>();
            const RE::FormID ench = xe && xe->enchantment ? xe->enchantment->GetFormID() : 0;
            if (std::fabs(temper - 1.0f) < 1e-4f && ench == 0) return nullptr;
            const InstanceKey key{ obj->GetFormID(), static_cast<int32_t>(std::lround(temper * 1000.0f)), ench };
            if (const auto epoch = catalog.GradingEpoch(); epoch != g_instancesEpoch) {
                g_instances.clear();
                g_instancesEpoch = epoch;
            }
            if (const auto it = g_instances.find(key); it != g_instances.end()) return it->second;
            std::shared_ptr<const Effect::CatalogEntry> made;
            if (auto e = catalog.InstanceEntry(obj, xl)) made = std::make_shared<const Effect::CatalogEntry>(std::move(*e));
            if (g_instances.size() >= kInstanceCacheMax) g_instances.clear();
            g_instances.emplace(key, made);
            return made;
        }

        // `xl` may be null (the base form's charge only); a non-null list only
        // when ExtraListsReadable().
        void ReadCharge(RE::TESBoundObject* obj, const RE::ExtraDataList* xl, HeldItem& h)
        {
            float maxCharge = 0.0f;
            if (const auto* ench = obj->As<RE::TESEnchantableForm>(); ench && ench->amountofEnchantment > 0) {
                maxCharge = static_cast<float>(ench->amountofEnchantment);
            }
            const auto* xe = xl ? xl->GetByType<RE::ExtraEnchantment>() : nullptr;
            if (xe && xe->charge > 0) maxCharge = static_cast<float>(xe->charge);
            if (!(maxCharge > 0.0f)) return;
            h.hasCharge = true;
            h.chargeFraction = 1.0f;   // no ExtraCharge: full
            if (const auto* xc = xl ? xl->GetByType<RE::ExtraCharge>() : nullptr) {
                h.chargeFraction = std::clamp(xc->charge / maxCharge, 0.0f, 1.0f);
            }
        }

        // Inside the post-load window (Util::IsExtraListStable false) the
        // engine is still finalizing inventory extra data and reading it can
        // crash (the registries gate the same way). Then no extra list is
        // touched: one plain row per base form, "equipped" from the hands and
        // the nocked ammo only (armour reads unworn), no unique IDs, no
        // per-instance caps or stack charges -- and the context says so
        // (heldFull = 0). The next read after the window is a full one.
        HeldSet ReadHeld(bool stable)
        {
            HeldSet out;
            out.full = stable;
            auto& catalog = Effect::EffectCatalog::GetSingleton();
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player || !catalog.Ready()) return out;

            auto inventory = Util::GetInventorySafe(player, [&catalog](RE::TESBoundObject& o) {
                return catalog.FindOrMap(&o) != nullptr;   // 0.23.41: player-made potions too
            });
            const auto* ammo = player->GetCurrentAmmo();
            const auto* left = player->GetEquippedObject(true);
            const auto* right = player->GetEquippedObject(false);
            for (auto& [obj, data] : inventory) {
                auto& [count, entryData] = data;
                if (!obj || count <= 0) continue;
                const auto* entry = catalog.FindOrMap(obj);
                if (!entry) continue;
                const bool perStack = obj->Is(RE::FormType::Weapon) || obj->Is(RE::FormType::Armor) ||
                                      obj->Is(RE::FormType::Light);
                int32_t remaining = count;
                HeldItem plain{ .form = obj->GetFormID(), .entry = entry };
                if (stable && entryData && entryData->extraLists) {
                    for (auto* xl : *entryData->extraLists) {
                        if (!xl) continue;
                        const bool worn = xl->HasType<RE::ExtraWorn>() || xl->HasType<RE::ExtraWornLeft>();
                        // 0.23.53: favourited (ExtraHotkey, as WeaponRegistry
                        // reads it), and the vanilla hotkey bound (0-7).
                        bool fav = false;
                        int8_t hotkey = Core::DecisionLog::kNoHotkey;
                        if (const auto* xh = xl->GetByType<RE::ExtraHotkey>()) {
                            fav = true;
                            const auto key = static_cast<uint8_t>(xh->hotkey.underlying());
                            if (key < 8) hotkey = static_cast<int8_t>(key);
                        }
                        if (!perStack) {
                            plain.equipped = plain.equipped || worn;
                            plain.favorite = plain.favorite || fav;
                            if (hotkey != Core::DecisionLog::kNoHotkey) plain.hotkey = hotkey;
                            continue;
                        }
                        const auto* xu = xl->GetByType<RE::ExtraUniqueID>();
                        auto instance = InstanceFor(catalog, obj, xl);
                        HeldItem h{ .form = obj->GetFormID(), .uid = xu ? xu->uniqueID : uint16_t{ 0 },
                                    .count = std::max(1, static_cast<int32_t>(xl->GetCount())), .equipped = worn,
                                    .favorite = fav, .hotkey = hotkey, .entry = entry, .instance = std::move(instance) };
                        ReadCharge(obj, xl, h);
                        if (h.uid == 0 && !h.equipped && !h.instance && !(h.hasCharge && h.chargeFraction < 1.0f)) {
                            // A list that does not set the stack apart: part of
                            // the plain row (its favourite with it).
                            plain.favorite = plain.favorite || fav;
                            if (hotkey != Core::DecisionLog::kNoHotkey) plain.hotkey = hotkey;
                            continue;
                        }
                        remaining -= h.count;
                        out.items.push_back(std::move(h));
                    }
                }
                if (remaining > 0) {
                    plain.count = remaining;
                    plain.equipped = plain.equipped || obj == ammo || (!stable && (obj == left || obj == right));
                    if (obj->Is(RE::FormType::Weapon)) ReadCharge(obj, nullptr, plain);
                    out.items.push_back(plain);
                }
            }

            // Known spells (base and added), in hand = equipped. 0.23.53: in
            // the favourites when MagicFavorites lists them; the vanilla
            // hotkey is the index in its hotkeys array.
            std::unordered_set<RE::FormID> favSpells;
            std::unordered_map<RE::FormID, int8_t> spellKeys;
            if (const auto* mf = RE::MagicFavorites::GetSingleton()) {
                for (auto* f : mf->spells) {
                    if (f) favSpells.insert(f->GetFormID());
                }
                for (uint32_t i = 0; i < mf->hotkeys.size() && i < 8; ++i) {
                    if (auto* f = mf->hotkeys[i]) {
                        favSpells.insert(f->GetFormID());
                        spellKeys.try_emplace(f->GetFormID(), static_cast<int8_t>(i));
                    }
                }
            }
            std::unordered_set<RE::FormID> seen;
            auto addSpell = [&](RE::SpellItem* spell) {
                if (!spell || !seen.insert(spell->GetFormID()).second) return;
                const auto* entry = catalog.FindOrMap(spell);   // 0.23.41: spells no tome teaches too
                if (!entry) return;
                const auto key = spellKeys.find(spell->GetFormID());
                out.items.push_back(HeldItem{ .form = spell->GetFormID(), .equipped = spell == left || spell == right,
                                              .favorite = favSpells.contains(spell->GetFormID()),
                                              .hotkey = key != spellKeys.end() ? key->second : Core::DecisionLog::kNoHotkey,
                                              .entry = entry });
            };
            if (auto* base = player->GetActorBase()) {
                if (auto* list = base->GetSpellList(); list && list->spells) {
                    for (uint32_t i = 0; i < list->numSpells; ++i) addSpell(list->spells[i]);
                }
            }
            for (auto* spell : player->GetActorRuntimeData().addedSpells) addSpell(spell);
            return out;
        }

        /// The player's inventory or equipment changed since the last read.
        std::atomic<bool> g_heldDirty{ true };

        class HeldChangeSink final : public RE::BSTEventSink<RE::TESContainerChangedEvent>,
                                     public RE::BSTEventSink<RE::TESEquipEvent>
        {
        public:
            RE::BSEventNotifyControl ProcessEvent(const RE::TESContainerChangedEvent* e,
                                                  RE::BSTEventSource<RE::TESContainerChangedEvent>*) override
            {
                constexpr RE::FormID kPlayer = 0x14;
                if (e && (e->oldContainer == kPlayer || e->newContainer == kPlayer)) {
                    g_heldDirty.store(true, std::memory_order_relaxed);
                }
                return RE::BSEventNotifyControl::kContinue;
            }
            RE::BSEventNotifyControl ProcessEvent(const RE::TESEquipEvent* e,
                                                  RE::BSTEventSource<RE::TESEquipEvent>*) override
            {
                if (e && e->actor.get() == RE::PlayerCharacter::GetSingleton()) {
                    g_heldDirty.store(true, std::memory_order_relaxed);
                }
                return RE::BSEventNotifyControl::kContinue;
            }
        };
        HeldChangeSink g_heldChangeSink;

        /// The held set. `fresh` (a press) always reads; otherwise the cache
        /// serves until the inventory or equipment changes or kHeldCacheSec
        /// passes, and a basic read (inside the post-load window) is redone as
        /// soon as a full one is possible. `readMs`: the time spent reading
        /// (0 for a cache hit).
        std::shared_ptr<const HeldSet> Held(double nowSec, double& readMs, bool fresh)
        {
            readMs = 0.0;
            const bool stable = ExtraListsReadable();
            std::lock_guard lock(g_heldMutex);
            const bool upgrade = g_held && !g_held->full && stable;
            const bool dirty = g_heldDirty.load(std::memory_order_relaxed);
            if (!g_held || fresh || upgrade || dirty || nowSec - g_heldAt >= kHeldCacheSec || nowSec < g_heldAt) {
                const auto t0 = Clock::now();
                g_heldDirty.store(false, std::memory_order_relaxed);   // before the read: a change during it re-dirties
                if (stable) {
                    Huginn_ZONE_NAMED("SelectionV3::ReadHeld full");
                    g_held = std::make_shared<const HeldSet>(ReadHeld(stable));
                }
                else {
                    Huginn_ZONE_NAMED("SelectionV3::ReadHeld basic");
                    g_held = std::make_shared<const HeldSet>(ReadHeld(stable));
                }
                g_heldAt = nowSec;
                readMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            }
            return g_held;
        }

        // =====================================================================
        // PER TICK -- the eligible rows with their cross-features, the needs
        // =====================================================================
        struct TickState
        {
            uint64_t cacheGeneration = UINT64_MAX;
            std::vector<PipelineStateCache::EligibleRow> eligible;
            // 0.23.46: what the same run's filters dropped, and why.
            std::vector<Core::Filter::Dropped> filtered;
            // 0.23.53: the old engine's view of the same run (scorer
            // parameters, state features and hash, the drops' score parts).
            PipelineStateCache::OldScoreRun old;
            // The catalog entry of each eligible row, looked up once per run
            // (nullptr: not in the catalog); redone once the catalog is ready,
            // and when a held grading is published or cleared (0.24.52): a
            // held entry is freed two gradings and 60 s later, and a regrade
            // forces a run only while the pipeline is free to run.
            std::vector<const Effect::CatalogEntry*> entries;
            bool entriesFromReadyCatalog = false;
            std::uint64_t entriesEpoch = 0;   // EffectCatalog::GradingEpoch at the lookup
            std::vector<Row> rows;
            Core::Needs::NeedArray need{};
            Core::Needs::NeedArray input{};
        };

        std::mutex g_tickMutex;
        TickState g_tick;
        // A load arms the gate at the cache's generation: until the new
        // session's first pipeline run, the cache still holds the previous
        // save's candidates and page. Guarded by g_tickMutex.
        RunGate g_runGate;

        Row EligibleToRow(const PipelineStateCache::EligibleRow& e, const Effect::CatalogEntry* entry,
                          const State::PlayerActorState& player)
        {
            Row r;
            r.form = e.formID;
            r.uid = e.uniqueID;
            r.src = static_cast<uint8_t>(e.sourceType);
            r.flags = Flag::Eligible | (std::isfinite(e.utility) ? Flag::Scored : 0);
            r.util = e.utility;
            r.wildcardP = e.wildcardPropensity;
            r.old = e.old;   // 0.23.53: the run's score parts
            if (e.old.favorite) r.flags |= Flag::Favorite;
            // 0.23.56 (R8.2): the new model (in shadow at 0.23.56; the live
            // ranking since 0.24.0), and the D2 legacy feature, as the run
            // computed them (PipelineCoordinator::RankOnChoice / LogChoiceRows).
            r.mu = e.shadowMu;
            r.sd = e.shadowSd;
            r.lm = e.lnLearnMult;
            r.um = e.utilMissing;
            r.exNeed = e.exNeed;
            r.exCol = e.exCol;
            // 0.24.17: the D2 engine in shadow (PipelineCoordinator::
            // ShadowLegacyPages), logged only.
            r.legacyShadowMu = e.legacyShadowMu;
            r.legacyShadowRankA = e.legacyShadowRankA;
            r.legacyShadowRankB = e.legacyShadowRankB;
            r.legacyShadowKeyA = e.legacyShadowKeyA;
            r.legacyShadowKeyB0 = e.legacyShadowKeyB0;
            if (entry) {
                r.kind = static_cast<uint8_t>(entry->kind);
                r.cap = &entry->cap;
                Effect::StackInfo stack;
                stack.count = e.count;
                if (e.enchanted) {
                    stack.charge = e.chargeFraction;
                    stack.maxCharge = 1.0f;
                }
                SetCross(r, Effect::ComputeRuntimeFeatures(*entry, player, stack));
            }
            return r;
        }

        // 0.23.53: the learner's metrics and the recency boost for the rows
        // the run left without them (held rows it never gathered, a chosen row
        // added at the pick), read now against the run's state features and
        // state hash. Rows that are neither held nor eligible (a shown row
        // missing from both) are left alone, and nothing is read without a
        // run (no state features to read against).
        void FillLearner(std::vector<Row>& rows, const PipelineStateCache::OldScoreRun& old)
        {
            if (!old.run.valid || old.run.phi.size() != Learning::StateFeatures::NUM_FEATURES) return;
            if (!g_featureBanditLearner || !g_usageMemory) return;
            const bool any = std::ranges::any_of(rows, [](const Row& r) {
                return (r.flags & (Flag::Held | Flag::Eligible)) && !r.old.HasLearner();
            });
            if (!any) return;
            std::array<float, Learning::StateFeatures::NUM_FEATURES> phi{};
            std::copy(old.run.phi.begin(), old.run.phi.end(), phi.begin());
            const auto learner = g_featureBanditLearner->AcquireReader();
            const auto usage = g_usageMemory->AcquireReader(old.stateHash);
            for (auto& r : rows) {
                if (!(r.flags & (Flag::Held | Flag::Eligible)) || r.old.HasLearner()) continue;
                const auto m = learner.GetMetrics(r.form, phi);
                r.old.est = m.rewardEstimate;
                r.old.alpha = m.confidence;
                r.old.trains = m.trains;
                r.old.ucb = m.ucb;
                r.old.rec = usage.GetRecencyBoost(r.form);
            }
        }

        // The hands and the nocked ammo of the last few ticks, for preEquipped.
        struct HandSnapshot
        {
            double tSec = -1e300;
            RE::FormID left = 0, right = 0, ammo = 0;
        };
        std::mutex g_handMutex;
        std::array<HandSnapshot, 8> g_hands{};
        size_t g_handNext = 0;

        void RecordHands(double nowSec)
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player) return;
            HandSnapshot h;
            h.tSec = nowSec;
            if (const auto* o = player->GetEquippedObject(true)) h.left = o->GetFormID();
            if (const auto* o = player->GetEquippedObject(false)) h.right = o->GetFormID();
            if (const auto* a = player->GetCurrentAmmo()) h.ammo = a->GetFormID();
            std::lock_guard lock(g_handMutex);
            g_hands[g_handNext] = h;
            g_handNext = (g_handNext + 1) % g_hands.size();
        }

        bool WasEquippedBefore(RE::FormID form, double pressSec)
        {
            std::lock_guard lock(g_handMutex);
            const HandSnapshot* best = nullptr;
            for (const auto& h : g_hands) {
                if (h.tSec <= pressSec - kPreEquippedLeadSec && (!best || h.tSec > best->tSec)) best = &h;
            }
            return best && form != 0 && (best->left == form || best->right == form || best->ammo == form);
        }

        // =====================================================================
        // EPISODES
        // =====================================================================
        /// What a stretch of an episode carries: the context taken when the
        /// stretch began (the onset, or the lap that began it; its record
        /// joins that context) and the episode's onset time, which a lap
        /// keeps (0.23.51, core/NeedEpisodes.h "lap").
        struct EpisodeData
        {
            std::shared_ptr<const DL::Context> ctx;
            std::string onsetUtc;
        };
        std::mutex g_episodeMutex;
        Core::Needs::EpisodeTracker<EpisodeData> g_episodes;

        std::atomic<uint64_t> g_nextContext{ 0 };

        // The held set (and with it every per-instance cap, which runs the
        // effect mapper) is read once on the first update tick after a load at
        // which extra lists may be read, so that cost lands there and not on
        // the first press, menu or onset. Reset() re-arms it.
        std::atomic<bool> g_heldWarm{ false };

        // =====================================================================
        // THE MENU -- the context taken when a pausing selection menu opened
        // =====================================================================
        struct MenuVisit
        {
            std::shared_ptr<const DL::Context> ctx;   // the context taken when the menu opened
            std::string name;
            bool open = false;
            Clock::time_point openedAt{};
            Clock::time_point closedAt{};
            uint64_t ticks = 0;            // update ticks while it was open
            uint64_t pausedTicks = 0;      // ... of which with the game paused
            uint64_t startGeneration = 0;  // pipeline runs while open = generation delta
        };
        std::mutex g_menuMutex;
        MenuVisit g_menu;

        /// A pick from a selection menu -- inventory, magic AND favourites --
        /// joins the context taken when the menu opened: the page the player
        /// turned away from. 0.23.16 reverts R4's default B (1fac244), which
        /// joined favourites picks at the press: "if we are reaching into the
        /// favorites menu huginn has failed in some way" (the user, 2026-10-09),
        /// so a favourites pick is a reach-in like the others; and on LoreRim
        /// the favourites menu pauses the game ("FavoritesMenu was open 4830
        /// ms: 45 update tick(s) inside (9.3/s, 45 with the game paused), 10
        /// pipeline run(s)"), so the pipeline repages inside it and the
        /// press-time page is not the one the player saw before reaching in.
        bool IsPausingMenuVia(std::string_view via)
        {
            return via.starts_with("inventory menu") || via.starts_with("favorites menu") ||
                   via.starts_with("magic menu") || via.starts_with("menu (just closed)");
        }

        bool JoinsAtOpen(const RE::BSFixedString& menuName)
        {
            return PlayerInputGate::IsSelectionMenu(menuName);
        }

        // =====================================================================
        // STATS
        // =====================================================================
        std::mutex g_statsMutex;
        Stats g_stats;
        double g_tickSumUs = 0.0;
        double g_buildSumMs = 0.0;

        // =====================================================================
        // CONTEXTS
        // =====================================================================
        std::shared_ptr<const DL::Context> BuildContext(const char* why, std::string menu)
        {
            Huginn_ZONE_NAMED("SelectionV3::BuildContext");
            const auto now = Clock::now();
            auto ctx = std::make_shared<DL::Context>();
            ctx->id = ++g_nextContext;
            ctx->utc = NowUtc();
            ctx->tSec = Sec(now);
            ctx->why = why;
            ctx->menu = std::move(menu);
            std::vector<PipelineStateCache::EligibleRow> wildcardRows;   // eligible rows with a propensity
            std::vector<Core::Filter::Dropped> filtered;
            PipelineStateCache::OldScoreRun old;   // 0.23.53
            RunGate gate;
            {
                std::lock_guard lock(g_tickMutex);
                ctx->need = g_tick.need;
                ctx->input = g_tick.input;
                ctx->rows = g_tick.rows;
                filtered = g_tick.filtered;
                old = g_tick.old;
                for (const auto& e : g_tick.eligible) {
                    if (std::isfinite(e.wildcardPropensity)) wildcardRows.push_back(e);
                }
                gate = g_runGate;
            }

            auto page = PipelineStateCache::GetSingleton().TakeShown();
            // A page from before this session's first run is the previous
            // save's: not logged (pipe.ok = 0, no shown rows).
            if (!gate.IsCurrent(page.generation)) {
                page.valid = false;
                page.shown.clear();
            }
            ctx->pipeValid = page.valid;
            ctx->page = page.valid ? static_cast<int>(page.page) : -1;
            ctx->pageSlots = page.valid ? static_cast<int>(page.pageSlots) : 0;
            ctx->pipeAgeMs = page.valid ? page.ageMs : 0.0f;

            const auto player = State::StateManager::GetSingleton().GetPlayerState();
            auto& catalog = Effect::EffectCatalog::GetSingleton();

            // Held items: flag the eligible rows, add the rest.
            double heldMs = 0.0;
            const auto held = Held(ctx->tSec, heldMs, std::string_view(why) == "press");
            ctx->heldFull = held->full;
            std::unordered_map<uint64_t, size_t> index;
            index.reserve((ctx->rows.size() + held->items.size()) * 2);
            auto key = [](RE::FormID f, uint16_t uid) { return (static_cast<uint64_t>(uid) << 32) | f; };
            for (size_t i = 0; i < ctx->rows.size(); ++i) index.try_emplace(key(ctx->rows[i].form, ctx->rows[i].uid), i);
            ctx->rows.reserve(ctx->rows.size() + held->items.size());
            for (const auto& h : held->items) {
                const Effect::CatalogEntry& use = h.instance ? *h.instance : *h.entry;
                Effect::StackInfo stack;
                stack.count = h.count;
                if (h.hasCharge) {
                    stack.charge = h.chargeFraction;
                    stack.maxCharge = 1.0f;
                }
                const auto f = Effect::ComputeRuntimeFeatures(use, player, stack);
                if (const auto it = index.find(key(h.form, h.uid)); it != index.end()) {
                    auto& r = ctx->rows[it->second];
                    r.flags |= Flag::Held | (h.equipped ? Flag::Equipped : 0) | (h.favorite ? Flag::Favorite : 0);
                    if (h.hotkey != Core::DecisionLog::kNoHotkey) r.hotkey = h.hotkey;
                    if (h.instance) {
                        r.cap = &h.instance->cap;
                        r.capOwner = std::shared_ptr<const Core::Effect::Cap>(h.instance, &h.instance->cap);
                    }
                    SetCross(r, f);   // the inventory's count, the stack's own charge and cap
                    continue;
                }
                Row r;
                r.form = h.form;
                r.uid = h.uid;
                r.kind = static_cast<uint8_t>(use.kind);
                r.flags = Flag::Held | (h.equipped ? Flag::Equipped : 0) | (h.favorite ? Flag::Favorite : 0);
                r.hotkey = h.hotkey;
                r.cap = &use.cap;
                if (h.instance) r.capOwner = std::shared_ptr<const Core::Effect::Cap>(h.instance, &h.instance->cap);
                SetCross(r, f);
                index.try_emplace(key(r.form, r.uid), ctx->rows.size());
                ctx->rows.push_back(std::move(r));
            }

            // The page: mark what was shown. A propensity stays only on a row
            // shown as a wildcard. A shown stack is matched by FormID and
            // unique ID first, then by FormID alone (an assignment without one).
            for (auto& r : ctx->rows) r.wildcardP = kNone;
            for (const auto& s : page.shown) {
                Row* hit = nullptr;
                if (const auto it = index.find(key(s.formID, s.uniqueID)); it != index.end() &&
                                                                         !(ctx->rows[it->second].flags & Flag::Shown)) {
                    hit = &ctx->rows[it->second];
                }
                for (auto& r : ctx->rows) {
                    if (hit) break;
                    if (r.form == s.formID && !(r.flags & Flag::Shown)) {
                        hit = &r;
                        if (r.flags & Flag::Eligible) break;
                    }
                }
                if (!hit) {
                    Row r;
                    r.form = s.formID;
                    r.uid = s.uniqueID;
                    if (const auto* entry = catalog.FindOrMapId(s.formID)) {
                        r.kind = static_cast<uint8_t>(entry->kind);
                        r.cap = &entry->cap;
                    }
                    ctx->rows.push_back(std::move(r));
                    hit = &ctx->rows.back();
                }
                hit->flags |= Flag::Shown;
                hit->slot = static_cast<int8_t>(std::min<size_t>(s.slotIndex, 127));
                switch (s.type) {
                case Slot::AssignmentType::Wildcard: hit->flags |= Flag::Wildcard; break;
                case Slot::AssignmentType::Override: hit->flags |= Flag::Override; break;
                case Slot::AssignmentType::Remembered: hit->flags |= Flag::Remembered; break;
                default: break;
                }
            }
            for (auto& r : ctx->rows) {
                if (!(r.flags & Flag::Wildcard)) continue;
                for (const auto& e : wildcardRows) {
                    if (e.formID == r.form && e.uniqueID == r.uid) {
                        r.wildcardP = e.wildcardPropensity;
                        break;
                    }
                }
            }

            // 0.23.46: why the filters dropped each row that is not eligible,
            // and how much of each row's effect is already up (doc 11 step 3);
            // the player's summons, their limit and their sources (steps 3-4).
            {
                const auto coverage = State::StateManager::GetSingleton().GetCoverage();
                ctx->refreshPriorSec = State::StateManager::GetSingleton().GetRefreshPriorSec();
                for (auto& r : ctx->rows)
                    Annotate(r, coverage.valid ? &coverage.active : nullptr, filtered, old.dropped, ctx->refreshPriorSec);
                ctx->summon.valid = true;
                ctx->summon.count = player.buffs.summonCount;
                ctx->summon.limit = player.buffs.summonLimit;
                ctx->summon.list = coverage.commanded;
            }

            // The hostile target's race (perceivable: its name and look are on
            // screen; the race map keys on it).
            const auto targets = State::StateManager::GetSingleton().GetTargets();
            if (targets.primary && targets.primary->isHostile && !targets.primary->isDead) {
                if (const auto* actor = RE::TESForm::LookupByID<RE::Actor>(targets.primary->actorFormID)) {
                    if (const auto* race = actor->GetRace()) {
                        if (const char* edid = race->GetFormEditorID(); edid && *edid) ctx->race = edid;
                    }
                }
            }

            // Where and when (0.23.41): the darkness need reads 1 - the held
            // light, or 0 in open daylight; the fit gets the cell type, the
            // hour, the open-daylight flag and the raw light to condition on.
            {
                const auto world = State::StateManager::GetSingleton().GetWorldState();
                const auto sensors = State::StateManager::GetSingleton().GetNeedSensors();
                ctx->env.valid = true;
                ctx->env.interior = world.isInterior;
                ctx->env.hour = world.timeOfDay;
                ctx->env.openDaylight = sensors.openDaylight;
                ctx->env.light = world.lightLevel;
            }

            if (g_utilityScorer) {
                const auto& wc = g_utilityScorer->GetWildcardManager();
                ctx->wildcardBase = wc.GetBaseProbability();
                ctx->wildcardMax = wc.GetMaxProbability();
            }

            // 0.23.53: the old engine's run behind the eligible rows, and the
            // learner's metrics for the held rows it never gathered. Only a
            // run of this session (as for the page).
            if (gate.IsCurrent(page.generation) && old.run.valid) {
                FillLearner(ctx->rows, old);
                ctx->old = old.run;
            }
            // 0.23.56 (R8.2): the held rows the run never gathered, scored by
            // the new model with the run's own tick (learning/ChoiceShadow.h).
            if (gate.IsCurrent(page.generation) && old.shadow) {
                for (auto& r : ctx->rows) {
                    if ((r.flags & Flag::Held) && !std::isfinite(r.mu)) ScoreLoggedRow(*old.shadow, r);
                }
            }
            // Kept until the decision is written: no held entry's cap by address.
            for (auto& r : ctx->rows) OwnTransientCap(r, catalog);

            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - now).count();
            {
                std::lock_guard lock(g_statsMutex);
                ++g_stats.contextsBuilt;
                g_buildSumMs += ms;
                g_stats.buildMeanMs = g_buildSumMs / static_cast<double>(g_stats.contextsBuilt);
                g_stats.buildMaxMs = std::max(g_stats.buildMaxMs, ms);
                g_stats.heldReadMaxMs = std::max(g_stats.heldReadMaxMs, heldMs);
                g_stats.heldReads += heldMs > 0.0 ? 1 : 0;
            }
            logger::debug("[SelectionV3] context {} ({}): {} rows in {:.2f} ms (held {}{:.2f} ms{})"sv, ctx->id, why,
                ctx->rows.size(), ms, heldMs > 0.0 ? "read " : "cached ", heldMs, held->full ? "" : ", basic");
            Huginn_PLOT("SelectionV3 rows per context", static_cast<int64_t>(ctx->rows.size()));
            return ctx;
        }

        void ResolveChosen(Decision& d, bool preferShown)
        {
            const auto& rows = d.ctx->rows;
            int found = -1;
            for (size_t i = 0; i < rows.size(); ++i) {
                if (rows[i].form != d.form) continue;
                if (found < 0) found = static_cast<int>(i);
                if (preferShown && (rows[i].flags & Flag::Shown)) {
                    found = static_cast<int>(i);
                    break;
                }
                if (!preferShown && (rows[i].flags & Flag::Eligible)) {
                    found = static_cast<int>(i);
                    break;
                }
            }
            if (found >= 0) {
                d.row = found;
                return;
            }
            Row r;
            r.form = d.form;
            r.flags = Flag::AddedAtPick | Flag::Held;
            if (const auto* entry = Effect::EffectCatalog::GetSingleton().FindOrMapId(d.form)) {
                r.kind = static_cast<uint8_t>(entry->kind);
                r.cap = &entry->cap;
            }
            {
                // 0.23.46: annotated as the context's rows are, at the confirmation.
                // 0.23.53: with the learner's metrics, against the context's run.
                std::vector<Core::Filter::Dropped> filtered;
                PipelineStateCache::OldScoreRun old;
                {
                    std::lock_guard lock(g_tickMutex);
                    filtered = g_tick.filtered;
                    old = g_tick.old;
                }
                const auto coverage = State::StateManager::GetSingleton().GetCoverage();
                // The context's centre, so the added row and the context's
                // rows sit under one head.
                Annotate(r, coverage.valid ? &coverage.active : nullptr, filtered, old.dropped,
                    d.ctx->refreshPriorSec);
                if (old.shadow) ScoreLoggedRow(*old.shadow, r);   // R8.2
                OwnTransientCap(r, Effect::EffectCatalog::GetSingleton());
                d.added.push_back(std::move(r));
                if (d.ctx->old.valid) {
                    // The state features the context's rows were read against
                    // (the tick's run may be newer); the hash is the tick's.
                    old.run = d.ctx->old;
                    FillLearner(d.added, old);
                }
            }
            d.row = static_cast<int>(rows.size());
        }

        Decision MakeDecision(Outcome outcome, uint32_t gen)
        {
            Decision d;   // seq: the writer's, in write order
            d.utc = NowUtc();
            d.launch = g_launchStamp;
            d.list = g_listName;
            d.character = g_activeCharacterID.load(std::memory_order_relaxed);
            d.gen = gen;
            d.outcome = outcome;
            return d;
        }

        // =====================================================================
        // THE WRITER -- a background thread, as the v2 log's
        // =====================================================================
        class Writer
        {
        public:
            static Writer& Get()
            {
                // Leaked on purpose: a thread joined from a static destructor
                // runs inside DLL_PROCESS_DETACH, where joining can deadlock.
                static auto* writer = new Writer();
                return *writer;
            }

            void Enqueue(Decision d)
            {
                {
                    std::lock_guard lock(m_mutex);
                    if (m_queue.size() >= kMaxQueued) {
                        ++m_droppedSinceWarn;
                        {
                            std::lock_guard s(g_statsMutex);
                            ++g_stats.dropped;
                        }
                        if (!m_warnedFull) {
                            logger::warn("[SelectionV3] writer is {} records behind -- dropping records"sv, kMaxQueued);
                            m_warnedFull = true;
                        }
                        return;
                    }
                    m_queue.push_back(std::move(d));
                    ++m_pending;
                    Huginn_PLOT("SelectionV3 queue depth", static_cast<int64_t>(m_queue.size()));
                }
                m_cv.notify_one();
            }

            bool Flush(std::chrono::milliseconds timeout)
            {
                std::unique_lock lock(m_mutex);
                return m_idle.wait_for(lock, timeout, [this] { return m_pending == 0; });
            }

            std::filesystem::path Path()
            {
                std::lock_guard lock(m_mutex);
                return m_path;
            }

        private:
            Writer()
            {
                std::thread([this] {
                    Huginn_SET_THREAD("Huginn SelectionV3 writer");
                    Run();
                }).detach();
            }

            void Run()
            {
                for (;;) {
                    Decision d;
                    {
                        std::unique_lock lock(m_mutex);
                        m_cv.wait(lock, [this] { return !m_queue.empty(); });
                        d = std::move(m_queue.front());
                        m_queue.pop_front();
                        Huginn_PLOT("SelectionV3 queue depth", static_cast<int64_t>(m_queue.size()));
                    }
                    Write(d);
                    {
                        std::lock_guard lock(m_mutex);
                        --m_pending;
                        if (m_queue.empty()) {
                            // Drained: say what was lost, and warn again next time.
                            if (m_droppedSinceWarn > 0) {
                                logger::warn("[SelectionV3] writer caught up; {} record(s) were dropped"sv,
                                    m_droppedSinceWarn);
                                m_droppedSinceWarn = 0;
                            }
                            m_warnedFull = false;
                        }
                        if (m_pending == 0) m_idle.notify_all();
                    }
                }
            }

            /// True when the file exists, is not empty and does not end in a
            /// newline (a record torn by a crash or a full disk).
            static bool EndsTorn(const std::filesystem::path& path)
            {
                std::ifstream in(path, std::ios::binary);
                if (!in) return false;
                in.seekg(0, std::ios::end);
                if (in.tellg() <= 0) return false;
                in.seekg(-1, std::ios::end);
                char last = 0;
                in.get(last);
                return last != '\n';
            }

            bool Open()
            {
                const auto dir = SKSE::log::log_directory();
                if (!dir) return false;
                const bool test = TestHarness::Active();
                const auto path = *dir / (test ? kTestFileName : kFileName);
                // Test mode starts the test file afresh once per launch; the
                // player's file is appended across launches (each launch is a
                // segment of its own: it starts with a head line).
                const bool truncate = test && !m_truncatedTest;
                const bool torn = !truncate && EndsTorn(path);
                const auto mode = std::ios::binary | (truncate ? std::ios::trunc : std::ios::app);
                m_out.open(path, mode);
                if (!m_out.is_open()) return false;
                m_truncatedTest = m_truncatedTest || test;
                std::error_code ec;
                m_fileBytes = std::filesystem::exists(path, ec) ? std::filesystem::file_size(path, ec) : 0;
                {
                    std::lock_guard lock(m_mutex);
                    m_path = path;
                }
                if (torn) {
                    // Start on a line of our own; the reader skips the torn one.
                    m_out << '\n';
                    ++m_fileBytes;
                    logger::warn("[SelectionV3] {} ended in a torn record; starting on a new line"sv,
                        path.filename().string());
                }
                const size_t headBytes =
                    WriteHead(CurrentCurves(), State::StateManager::GetSingleton().GetRefreshPriorSec());
                logger::info("[SelectionV3] writing {} ({} bytes before this launch's segment)"sv, path.string(),
                    m_fileBytes - headBytes);
                return true;
            }

            /// The [Needs] curves in force, for the head (0.23.41).
            static std::vector<Core::Needs::Curve> CurrentCurves()
            {
                const auto table = Needs::NeedSettings::GetSingleton().GetCurves();
                return { table.begin(), table.end() };
            }

            /// Start a segment: a head line with the curves in force. Returns
            /// its size in bytes.
            size_t WriteHead(std::vector<Core::Needs::Curve> curves, float refreshPriorSec)
            {
                Head head;
                head.launch = g_launchStamp;
                head.list = g_listName;
                head.build = std::format("{} ({})", Huginn::VERSION_STRING, Huginn::GIT_COMMIT);
                for (size_t i = 0; i < Candidate::SOURCE_TYPE_COUNT; ++i) {
                    head.sourceNames.emplace_back(Candidate::SourceTypeToString(static_cast<Candidate::SourceType>(i)));
                }
                const auto& p = g_episodes.Params();
                head.onset = p.onset;
                head.expiry = p.expiry;
                head.minSec = p.minSec;
                head.graceSec = p.graceSec;
                head.answerSlackSec = p.answerSlackSec;
                head.lapSec = p.lapSec;
                head.lapMaxStepSec = p.lapMaxStepSec;
                head.lapIdleSec = p.lapIdleSec;
                head.curves = std::move(curves);
                m_headCurves = head.curves;
                head.refreshPriorSec = refreshPriorSec;
                m_headRefreshPriorSec = head.refreshPriorSec;
                if (g_choiceLearner && g_choiceLearner->Ready()) {   // 0.23.56 (R8.2)
                    auto [created, sha] = g_choiceLearner->FileIdentity();
                    head.bootstrapCreatedUtc = std::move(created);
                    head.bootstrapSha256 = std::move(sha);
                }
                const std::string line = m_encoder.BeginSegment(head);
                m_ctxSeen.clear();
                m_out << line;
                m_fileBytes += line.size();
                return line.size();
            }

            /// Rename the full file aside; the next record opens a new one. A
            /// failed rename (the file held open elsewhere) keeps appending to
            /// the current file and does not try again this launch -- rather
            /// than reopening, re-heading and re-defining every cap and context
            /// on every following record.
            void Rotate()
            {
                const auto path = Path();
                std::error_code ec;
                for (int n = 1; n < 1000; ++n) {
                    auto rotated = path;
                    rotated.replace_filename(std::format("Huginn_Selections_v3-{}-{}.jsonl", g_launchStamp, n));
                    if (std::filesystem::exists(rotated, ec)) continue;
                    m_out.close();
                    std::filesystem::rename(path, rotated, ec);
                    if (ec) {
                        logger::warn("[SelectionV3] {} reached {} MB but could not be renamed ({}): appending to it "
                                     "for the rest of this launch"sv,
                            path.filename().string(), kRotateBytes >> 20, ec.message());
                        m_rotationFailed = true;
                        m_out.open(path, std::ios::binary | std::ios::app);   // same segment: tables stay valid
                        return;
                    }
                    logger::info("[SelectionV3] {} reached {} MB: kept as {}"sv, path.filename().string(),
                        kRotateBytes >> 20, rotated.filename().string());
                    m_truncatedTest = false;   // a rotated test file starts afresh too
                    return;
                }
                m_rotationFailed = true;   // a thousand rotated files this launch: stop rotating
            }

            void Write(Decision d)
            {
                Huginn_ZONE_NAMED("SelectionV3::Write");
                if (!m_out.is_open() && !Open()) {
                    if (!m_warnedOpen) {
                        logger::error("[SelectionV3] cannot open the v3 log for append"sv);
                        m_warnedOpen = true;
                    }
                    return;
                }
                // A hot reload changed the [Needs] curves (0.23.41): a new
                // segment, so every record after it sits under a head that
                // names the curves its values came from. A context taken
                // before the reload but written after it is the one record
                // that can carry the old curves' values.
                // R8.1 (0.23.55): the same for [Scoring] fRefreshPriorSec,
                // covered(i)'s left(r) centre, which the head records. The
                // centre is the one the record's rows were computed with (the
                // context's snapshot), not the live value, so a reload between
                // capture and write cannot split them.
                const float centre = d.ctx ? d.ctx->refreshPriorSec
                                           : State::StateManager::GetSingleton().GetRefreshPriorSec();
                if (auto curves = CurrentCurves(); curves != m_headCurves) {
                    WriteHead(std::move(curves), centre);
                    logger::info("[SelectionV3] [Needs] curves changed: new segment (head line written)"sv);
                }
                else if (centre != m_headRefreshPriorSec) {
                    WriteHead(std::move(curves), centre);
                    logger::info("[SelectionV3] [Scoring] fRefreshPriorSec changed: new segment (head line written)"sv);
                }
                d.seq = ++m_seq;
                const bool ctxNew = d.ctx && !m_ctxSeen.contains(d.ctx->id);
                const size_t capsBefore = m_encoder.CapsDefined();
                const std::string lines = m_encoder.Encode(d);
                if (d.ctx) m_ctxSeen.insert(d.ctx->id);
                {
                    Huginn_ZONE_NAMED("SelectionV3::WriteFlush");
                    m_out << lines;
                    m_out.flush();
                }
                if (!m_out) {
                    if (!m_warnedWrite) {
                        logger::error("[SelectionV3] write failed -- reopening on the next record (one record lost)"sv);
                        m_warnedWrite = true;
                    }
                    m_out.close();
                    m_out.clear();
                    --m_seq;   // the record never reached the file: its number is reused, no gap
                    return;
                }
                m_fileBytes += lines.size();
                const size_t capsNew = m_encoder.CapsDefined() - capsBefore;
                {
                    std::lock_guard lock(g_statsMutex);
                    ++g_stats.written;
                    switch (d.outcome) {
                    case Outcome::Key: ++g_stats.writtenKey; break;
                    case Outcome::Wheel: ++g_stats.writtenWheel; break;
                    case Outcome::Menu: ++g_stats.writtenMenu; break;
                    case Outcome::Nothing: ++g_stats.writtenNothing; break;
                    }
                    g_stats.bytes += lines.size();
                    g_stats.ctxWritten += ctxNew ? 1 : 0;
                    g_stats.capsWritten += capsNew;
                }
                logger::debug("[SelectionV3] seq={} out={} rows={} bytes={} (context {}, {} new cap(s))"sv, d.seq,
                    OutcomeName(d.outcome), d.ctx ? d.ctx->rows.size() + d.added.size() : d.added.size(), lines.size(),
                    ctxNew ? "new" : "shared", capsNew);
                if (m_fileBytes >= kRotateBytes && !m_rotationFailed) Rotate();
            }

            std::mutex m_mutex;
            std::condition_variable m_cv;
            std::condition_variable m_idle;
            std::deque<Decision> m_queue;
            size_t m_pending = 0;
            bool m_warnedFull = false;
            uint64_t m_droppedSinceWarn = 0;
            std::filesystem::path m_path;

            // Writer thread only.
            Encoder m_encoder;
            std::ofstream m_out;
            std::uintmax_t m_fileBytes = 0;
            std::unordered_set<uint64_t> m_ctxSeen;   // for the debug line (the encoder decides)
            std::vector<Core::Needs::Curve> m_headCurves;   // the curves the current segment's head names
            float m_headRefreshPriorSec = Core::Refresh::kDefaultRefreshSec;   // the left(r) centre the head names (R8.1)
            uint64_t m_seq = 0;
            bool m_truncatedTest = false;
            bool m_rotationFailed = false;
            bool m_warnedOpen = false;
            bool m_warnedWrite = false;
        };

        /// 0.24.17: one pick into the [Soak] heartbeat's D2 shadow tally
        /// (core/ShadowCompare.h): a key or wheel pick, or a menu reach-in,
        /// with whether A's and the live ranking's stateless pages held the
        /// chosen item in the run behind its context. Reads the logged rows.
        void TallyShadowPick(const Decision& d)
        {
            const Row* chosen = nullptr;
            bool shadowRan = false;
            if (d.ctx) {
                const auto& rows = d.ctx->rows;
                for (const auto& r : rows) {
                    if (r.legacyShadowKeyA != Core::DecisionLog::kNoShadowKey) {
                        shadowRan = true;
                        break;
                    }
                }
                if (d.row >= 0 && static_cast<size_t>(d.row) < rows.size()) chosen = &rows[static_cast<size_t>(d.row)];
                else if (d.row >= 0 && static_cast<size_t>(d.row) - rows.size() < d.added.size())
                    chosen = &d.added[static_cast<size_t>(d.row) - rows.size()];
            }
            const std::int8_t legacyShadowChosenA = chosen ? chosen->legacyShadowKeyA : Core::DecisionLog::kNoShadowKey;
            const std::int8_t legacyShadowChosenB0 = chosen ? chosen->legacyShadowKeyB0 : Core::DecisionLog::kNoShadowKey;
            const auto legacyShadowPick = Core::ShadowCompare::ClassifyPick(d.outcome == Outcome::Nothing, d.repeat,
                d.outcome == Outcome::Key || d.outcome == Outcome::Wheel, Core::Reach::IsMenuVia(d.via), shadowRan,
                chosen != nullptr, legacyShadowChosenA, legacyShadowChosenB0);
            Telemetry::SoakMetrics::GetSingleton().RecordShadowPick(legacyShadowPick);
        }

        void Queue(Decision d)
        {
            TallyShadowPick(d);
            {
                std::lock_guard lock(g_statsMutex);
                switch (d.outcome) {
                case Outcome::Key: ++g_stats.key; break;
                case Outcome::Wheel: ++g_stats.wheel; break;
                case Outcome::Menu: ++g_stats.menu; break;
                case Outcome::Nothing: ++g_stats.nothing; g_stats.nothingLaps += d.byLap ? 1 : 0; break;
                }
                g_stats.unlearned += d.learned ? 0 : 1;
                g_stats.lastRows = (d.ctx ? d.ctx->rows.size() : 0) + d.added.size();
            }
            Writer::Get().Enqueue(std::move(d));
        }

        void AnswerEpisodes(double pressSec)
        {
            std::lock_guard lock(g_episodeMutex);
            g_episodes.OnSelection(pressSec);
        }

        // =====================================================================
        // PICKS THE FROZEN LEARNER DOES NOT TAKE (v3 only)
        // =====================================================================
        struct PendingPick
        {
            RE::FormID form = 0;
            std::string via;
            std::string skip;
            std::string caseLabel;
            bool consumable = false;
            Clock::time_point at{};
            Clock::time_point deadline{};
            DecisionCapture capture;
        };
        std::mutex g_pickMutex;
        std::vector<PendingPick> g_picks;

        void ConfirmPick(PendingPick& p, const char* how)
        {
            const auto now = Clock::now();
            Decision d = MakeDecision(Outcome::Menu, g_loadGeneration.load(std::memory_order_relaxed));
            d.form = p.form;
            d.name = FormName(p.form);
            d.src = EquipSourceToString(EquipSource::External);
            d.via = p.via;
            d.caseLabel = p.caseLabel;
            d.how = how;
            d.kind = p.consumable ? "consume" : "equip";
            d.confirmMs = std::chrono::duration<float, std::milli>(now - p.at).count();
            d.learned = false;
            d.skip = p.skip;
            d.ctx = p.capture.ctx;
            d.ctxAgeMs = p.capture.ageMs;
            d.open = p.capture.open;
            d.preEquipped = p.capture.preEquipped;
            if (!d.ctx) d.ctx = BuildContext("press", {});
            ResolveChosen(d, false);
            logger::info("[SelectionV3] {:08X} '{}' via {}: kept in the v3 log only (the learner skips it: {})"sv,
                d.form, d.name, d.via, d.skip);
            AnswerEpisodes(p.capture.pressSec);
            // R8.2: the frozen learner skips it, the new one does not (the fit
            // reads every pick): it never reaches the equip bus, so the
            // ChoiceSubscriber takes it here.
            ChoiceSubscriber::Ingest(d);
            Queue(std::move(d));
        }

        void TickPicks(Clock::time_point now)
        {
            std::vector<PendingPick> due;
            {
                std::lock_guard lock(g_pickMutex);
                for (auto it = g_picks.begin(); it != g_picks.end();) {
                    if (now >= it->deadline) {
                        due.push_back(std::move(*it));
                        it = g_picks.erase(it);
                    }
                    else {
                        ++it;
                    }
                }
            }
            for (auto& p : due) {
                if (!p.consumable && SelectionTracker::IsStillEquipped(p.form)) {
                    ConfirmPick(p, "still equipped");
                }
                else {
                    logger::debug("[SelectionV3] {:08X} not confirmed ({}): not recorded"sv, p.form,
                        p.consumable ? "count never dropped" : "no longer equipped");
                }
            }
        }

        // =====================================================================
        // THE MENU SINK
        // =====================================================================
        class MenuSink final : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
        {
        public:
            RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* e,
                                                  RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
            {
                if (!e || !PlayerInputGate::IsSelectionMenu(e->menuName)) return RE::BSEventNotifyControl::kContinue;
                const auto now = Clock::now();
                const std::string name(e->menuName.c_str());
                if (e->opening) {
                    // Every selection menu's picks join the menu-open context
                    // (favourites included again in 0.23.16, JoinsAtOpen).
                    auto ctx = JoinsAtOpen(e->menuName) ? BuildContext("menu", name) : nullptr;
                    std::lock_guard lock(g_menuMutex);
                    g_menu = MenuVisit{ .ctx = std::move(ctx), .name = name, .open = true, .openedAt = now,
                                        .startGeneration = PipelineStateCache::GetSingleton().Generation() };
                    return RE::BSEventNotifyControl::kContinue;
                }
                std::lock_guard lock(g_menuMutex);
                if (!g_menu.open || g_menu.name != name) return RE::BSEventNotifyControl::kContinue;
                g_menu.open = false;
                g_menu.closedAt = now;
                // The measurement the roadmap asked for (R4): does the update
                // loop tick inside a selection menu, and does the pipeline run?
                const double ms = std::chrono::duration<double, std::milli>(now - g_menu.openedAt).count();
                const uint64_t runs = PipelineStateCache::GetSingleton().Generation() - g_menu.startGeneration;
                const auto page = PipelineStateCache::GetSingleton().TakeShown();
                logger::info("[SelectionV3] {} was open {:.0f} ms: {} update tick(s) inside ({:.1f}/s, {} with the "
                             "game paused), {} pipeline run(s); page cache {:.0f} ms old at close"sv,
                    name, ms, g_menu.ticks, ms > 0 ? 1000.0 * static_cast<double>(g_menu.ticks) / ms : 0.0,
                    g_menu.pausedTicks, runs, page.ageMs);
                return RE::BSEventNotifyControl::kContinue;
            }
        };
        MenuSink g_menuSink;

        double g_tickFirstHalfUs = 0.0;   // update thread only: Tick's share of this tick
        bool g_wasDead = false;           // update thread only: the death line once per death
        // Guarded by g_episodeMutex: the lap clock's latest hold, so the debug
        // log gets one line per change (core/NeedEpisodes.h LapHoldFor).
        // Reset() re-arms it with the tracker, so the first hold after a load
        // is logged too.
        Core::Needs::LapHold g_lastLapHold = Core::Needs::LapHold::kNone;
        // 0.23.55, guarded by g_episodeMutex too: the menus behind the latest
        // kMenu hold, so a hold that passes from one menu to another is a
        // transition of its own.
        std::string g_lastLapHoldMenus;

        // =====================================================================
        // MENUS THAT BLOCK GAMEPLAY (0.23.55; core/LapHoldInputs.h)
        // =====================================================================
        // The rule reads the game's own menu flags and input contexts; these
        // are the values core mirrors.
        static_assert(Core::Needs::MenuFlag::kPausesGame == std::to_underlying(RE::UI_MENU_FLAGS::kPausesGame));
        static_assert(Core::Needs::MenuFlag::kUsesMenuContext == std::to_underlying(RE::UI_MENU_FLAGS::kUsesMenuContext));
        static_assert(Core::Needs::MenuFlag::kModal == std::to_underlying(RE::UI_MENU_FLAGS::kModal));
        static_assert(Core::Needs::MenuFlag::kInventoryItemMenu == std::to_underlying(RE::UI_MENU_FLAGS::kInventoryItemMenu));
        static_assert(Core::Needs::kContextGameplay == std::to_underlying(RE::UserEvents::INPUT_CONTEXT_ID::kGameplay));
        static_assert(Core::Needs::kContextTotal == std::to_underlying(RE::UserEvents::INPUT_CONTEXT_ID::kTotal));
        static_assert(Core::Needs::kContextNone == std::to_underlying(RE::UserEvents::INPUT_CONTEXT_ID::kNone));

        // Each open menu's classification as first seen in play, so the debug
        // log names every menu that was open while the clock ticked once per
        // load (with its flags, for the in-game check), not once per tick.
        // Keyed on what the rule reads (the blocking flag bits and the input
        // context), not the whole flag word: an overlay that toggles another
        // bit every frame (kRequiresUpdate, kUsesCursor) would otherwise log
        // at tick rate. A change in what the rule reads logs again.
        // The flags are read live on every tick, never cached for the
        // decision: a menu (or a mod) may change them while it is open.
        std::mutex g_menuSeenMutex;
        std::unordered_map<std::string, std::pair<std::uint32_t, std::uint32_t>> g_menuSeen;

        // The open menus that block gameplay input, by the game's own flags,
        // their names sorted and joined; empty when none does. Update tick
        // only, which in gameplay runs on a game job thread, not the main
        // thread where the UI mutates its menu map (THREADS in UpdateLoop.cpp:
        // no job tick overlapped a main-thread zone in the traces); the same
        // read the IsMenuOpen calls of this tick already make.
        std::string BlockingMenus(RE::UI* ui)
        {
            if (!ui) return {};
            std::vector<std::string> names;
            for (const auto& [name, entry] : ui->menuMap) {
                const RE::IMenu* menu = entry.menu.get();
                if (!menu || !menu->OnStack()) continue;
                const std::uint32_t flags = menu->menuFlags.underlying();
                const std::uint32_t context = menu->inputContext.underlying();
                const bool blocks = Core::Needs::MenuBlocksGameplay(flags, context);
                std::string menuName(name.c_str());
                {
                    const std::pair<std::uint32_t, std::uint32_t> ruleReads{ flags & Core::Needs::MenuFlag::kBlocking, context };
                    std::lock_guard lock(g_menuSeenMutex);
                    auto [it, added] = g_menuSeen.try_emplace(menuName, ruleReads);
                    if (added || it->second != ruleReads) {
                        it->second = ruleReads;
                        logger::debug("[SelectionV3] menu '{}' open in play: flags 0x{:X}, input context {}: {}"sv,
                            menuName, flags, context,
                            blocks ? "blocks gameplay (holds the lap clock)" : "an overlay (does not hold it)");
                    }
                }
                if (blocks) names.push_back(std::move(menuName));
            }
            std::sort(names.begin(), names.end());
            std::string joined;
            for (const auto& n : names) {
                if (!joined.empty()) joined += ", ";
                joined += n;
            }
            return joined;
        }

        void RecordTickCost(Clock::time_point t0)
        {
            const double us = g_tickFirstHalfUs + std::chrono::duration<double, std::micro>(Clock::now() - t0).count();
            g_tickFirstHalfUs = 0.0;
            std::lock_guard lock(g_statsMutex);
            g_tickSumUs += us;
            g_stats.tickMeanUs = g_stats.ticks ? g_tickSumUs / static_cast<double>(g_stats.ticks) : 0.0;
            g_stats.tickMaxUs = std::max(g_stats.tickMaxUs, us);
        }
    }

    void Register()
    {
        if (auto* ui = RE::UI::GetSingleton()) {
            ui->AddEventSink<RE::MenuOpenCloseEvent>(&g_menuSink);
            logger::info("[SelectionV3] menu sink registered"sv);
        }
        if (auto* events = RE::ScriptEventSourceHolder::GetSingleton()) {
            events->AddEventSink<RE::TESContainerChangedEvent>(&g_heldChangeSink);
            events->AddEventSink<RE::TESEquipEvent>(&g_heldChangeSink);
        }
    }

    void Tick(Clock::time_point now)
    {
        Huginn_ZONE_NAMED("SelectionV3::Tick");
        const auto t0 = Clock::now();
        const double nowSec = Sec(now);

        // 1. The needs and the eligible rows, with this tick's cross-features.
        const auto live = Needs::NeedMonitor::GetSingleton().Latest();
        const auto player = State::StateManager::GetSingleton().GetPlayerState();
        size_t rowCount = 0;
        {
            std::lock_guard lock(g_tickMutex);
            uint64_t generation = g_tick.cacheGeneration;
            bool newRun = PipelineStateCache::GetSingleton().TakeEligibleIfNewer(g_tick.cacheGeneration,
                g_tick.eligible, generation, &g_tick.filtered, &g_tick.old);
            g_tick.cacheGeneration = generation;
            if (newRun && !g_runGate.IsCurrent(generation)) {
                // The previous save's candidates, still cached after a load.
                g_tick.eligible.clear();
                g_tick.filtered.clear();
                g_tick.old = {};
            }
            auto& catalog = Effect::EffectCatalog::GetSingleton();
            // The epoch is read before the lookups: a grading published during
            // them is caught on the next tick.
            const auto epoch = catalog.GradingEpoch();
            if (newRun || (!g_tick.entriesFromReadyCatalog && catalog.Ready()) || epoch != g_tick.entriesEpoch) {
                g_tick.entriesEpoch = epoch;
                g_tick.entries.clear();
                g_tick.entries.reserve(g_tick.eligible.size());
                for (const auto& e : g_tick.eligible) g_tick.entries.push_back(catalog.FindOrMapId(e.formID));
                g_tick.entriesFromReadyCatalog = catalog.Ready();
            }
            if (live) {
                g_tick.need = live->vector.value;
                g_tick.input = live->vector.input;
            }
            // Every tick: the cross-features follow the live vitals, buffs and
            // launcher whether or not the pipeline ran.
            g_tick.rows.clear();
            g_tick.rows.reserve(g_tick.eligible.size());
            for (size_t i = 0; i < g_tick.eligible.size(); ++i) {
                g_tick.rows.push_back(EligibleToRow(g_tick.eligible[i], g_tick.entries[i], player));
            }
            rowCount = g_tick.rows.size();
        }
        RecordHands(nowSec);
        if (!g_heldWarm.load(std::memory_order_relaxed) && ExtraListsReadable() &&
            Effect::EffectCatalog::GetSingleton().Ready()) {
            Huginn_ZONE_NAMED("SelectionV3::WarmHeld");
            double ms = 0.0;
            const auto held = Held(nowSec, ms, false);
            g_heldWarm.store(true, std::memory_order_relaxed);
            logger::debug("[SelectionV3] held set warmed after the load: {} item(s) in {:.2f} ms"sv, held->items.size(), ms);
        }

        // 2. The menu measurement.
        auto* ui = RE::UI::GetSingleton();
        const bool paused = ui && ui->GameIsPaused();
        {
            std::lock_guard lock(g_menuMutex);
            if (g_menu.open) {
                ++g_menu.ticks;
                g_menu.pausedTicks += paused ? 1 : 0;
            }
        }

        // 3a. A death is not a decision (0.23.16): the open episodes and the
        // ones still in their grace are dropped, as a load drops them, and none
        // opens while the player is dead. Seen on vanilla+: a fatal fall wrote
        // `nothing` for falling (1.0 s) and loadout_restoration (28.7 s) 3 s
        // before the reload. Dropped rather than flagged: the reload that
        // follows starts a new session, the fit would drop a flagged record
        // anyway, and "nothing" keeps one meaning.
        auto* playerNow = RE::PlayerCharacter::GetSingleton();
        const bool dead = playerNow && playerNow->IsDead();
        if (dead) {
            std::size_t dropped = 0;
            {
                std::lock_guard lock(g_episodeMutex);
                dropped = g_episodes.Abandon();
            }
            if (!g_wasDead) {
                logger::debug("[SelectionV3] the player died: {} need episode(s) dropped, none recorded"sv, dropped);
            }
        }
        g_wasDead = dead;

        // 3. Episode onsets and ends -- not while the game is paused: the
        // world is frozen, so an onset or an expiry then is a wall-clock decay
        // or the player's own menu action, which a pick inside the still-open
        // episode answers. Ended episodes are judged in TickAfterSelections.
        // 0.23.51: a lap (core/NeedEpisodes.h) begins a new stretch of every
        // episode that has been open since the previous grid point; they all
        // fall on one tick and share one context, as onsets of one tick do.
        // A tick with an onset and a lap takes one context, tagged "onset", so
        // ctx.why alone does not mark every lap context: a record's ep.lap
        // says how its stretch began (0: at the onset; n: at the episode's
        // n-th lap), and ep.why how it ended ("end" or "lap").
        // The lap clock runs only while the player could press something:
        // it holds after lapIdleSec without input (a stick counts past the
        // game's own deadzone, UpdateHandler::SyncStickDeadzones), with the
        // movement controls disabled, in a dialogue, or (0.23.55) while an
        // open menu blocks gameplay input by its own flags (LapHoldFor).
        if (live && !paused && !dead) {
            Core::Needs::LapGate gate;
            gate.idleSec = Update::UpdateHandler::GetSingleton()->SecondsSinceInput(now);
            if (const auto* controls = RE::ControlMap::GetSingleton()) gate.controls = controls->IsMovementControlsEnabled();
            gate.dialogue = ui && ui->IsMenuOpen(RE::DialogueMenu::MENU_NAME);
            std::string menus = BlockingMenus(ui);
            gate.menu = !menus.empty();
            std::vector<size_t> onsets;
            std::vector<size_t> laps;
            Core::Needs::LapHold hold = Core::Needs::LapHold::kNone;
            Core::Needs::LapHold prevHold = Core::Needs::LapHold::kNone;
            std::string prevMenus;
            double active = 0.0;
            {
                std::lock_guard lock(g_episodeMutex);
                onsets = g_episodes.Tick(live->vector.value, nowSec, gate);
                laps = g_episodes.Laps();
                hold = g_episodes.Hold();
                active = g_episodes.ActiveSec();
                prevHold = g_lastLapHold;
                g_lastLapHold = hold;
                if (hold != Core::Needs::LapHold::kMenu) menus.clear();   // only a menu hold names its menus
                prevMenus = std::exchange(g_lastLapHoldMenus, menus);
            }
            if (hold != prevHold || menus != prevMenus) {
                // The reason the line names: the new hold's, or on release the
                // one that ended. A menu hold names its menus.
                const bool runs = hold == Core::Needs::LapHold::kNone;
                const auto why = runs ? prevHold : hold;
                const std::string& whyMenus = runs ? prevMenus : menus;
                logger::debug("[SelectionV3] lap clock {} ({}{}{}; active {:.0f}s)"sv,
                    runs ? "runs" : "holds", Core::Needs::LapHoldName(why),
                    whyMenus.empty() ? "" : ": ", whyMenus, active);
            }
            if (!onsets.empty() || !laps.empty()) {
                auto ctx = BuildContext(onsets.empty() ? "lap" : "onset", {});
                std::lock_guard lock(g_episodeMutex);
                for (const size_t k : onsets) g_episodes.SetPayload(k, EpisodeData{ ctx, ctx->utc });
                for (const size_t k : laps) {
                    if (auto* data = g_episodes.MutablePayload(k)) data->ctx = ctx;   // the onset's time is kept
                }
            }
        }

        {
            std::lock_guard lock(g_statsMutex);
            ++g_stats.ticks;
            g_stats.tickRows = rowCount;
        }
        g_tickFirstHalfUs = std::chrono::duration<double, std::micro>(Clock::now() - t0).count();
    }

    void TickAfterSelections(Clock::time_point now)
    {
        Huginn_ZONE_NAMED("SelectionV3::TickAfterSelections");
        const auto t0 = Clock::now();
        const double nowSec = Sec(now);
        auto* ui = RE::UI::GetSingleton();
        const bool paused = ui && ui->GameIsPaused();

        // 1. Every confirmation of this tick first: SelectionTracker's ran in
        // its Update just before this call; the v3-only picks (armour, stale,
        // learning off) confirm here. A confirmation answers the episodes its
        // press lies in, so it must land before they are judged.
        TickPicks(now);

        // 2. Then the ended episodes are judged. After a stall of the loop (a
        // hitch, a load door) a confirmation and the end of a grace can land on
        // one tick; judged in this order, the confirmation counts
        // (NeedEpisodesTests: "a confirmation on the grace-end tick").
        if (!paused) {
            std::vector<Core::Needs::EpisodeTracker<EpisodeData>::Episode> unanswered;
            {
                std::lock_guard lock(g_episodeMutex);
                unanswered = g_episodes.TakeUnanswered(nowSec);
            }
            size_t laps = 0;
            // One utc for the whole batch: the stretches one lap tick cut are
            // judged on one tick, and a reader tells the lap tick by the
            // records' (launch, gen, utc) (tools/fit fitlib.build laps="once").
            const std::string batchUtc = unanswered.empty() ? std::string{} : NowUtc();
            for (auto& e : unanswered) {
                if (!e.payload.ctx) continue;   // an onset whose context was never attached (not expected)
                Decision d = MakeDecision(Outcome::Nothing, g_loadGeneration.load(std::memory_order_relaxed));
                d.utc = batchUtc;
                d.ctx = std::move(e.payload.ctx);
                d.ctxAgeMs = static_cast<float>((nowSec - d.ctx->tSec) * 1000.0);
                d.need = static_cast<int>(e.need);
                d.durSec = e.endSec - e.startSec;
                d.peak = e.peak;
                d.onsetUtc = std::move(e.payload.onsetUtc);
                d.lap = e.lap;
                d.byLap = e.byLap;
                d.episodeSec = e.endSec - e.onsetSec;
                laps += e.byLap ? 1 : 0;
                // Laps: one line per lap tick below, not one per need
                // (a lap tick can close a dozen stretches at once).
                if (!e.byLap) {
                    logger::debug("[SelectionV3] nothing pressed: {} stretch {} of {:.1f}s (peak {:.2f}, episode {:.0f}s) "
                                  "ended unanswered"sv,
                        Core::Needs::kNeeds[e.need].id, d.lap, d.durSec, d.peak, d.episodeSec);
                }
                Queue(std::move(d));
            }
            if (laps) {
                logger::debug("[SelectionV3] nothing pressed: {} lapped stretch(es) unanswered"sv, laps);
            }
        }

        {
            std::lock_guard dl(g_episodeMutex);
            std::lock_guard sl(g_statsMutex);
            g_stats.episodesDroppedShort = g_episodes.DroppedShort();
        }
        RecordTickCost(t0);
    }

    DecisionCapture CaptureForPress(RE::FormID formID, EquipSource source, std::string_view via)
    {
        const auto now = Clock::now();
        DecisionCapture cap;
        cap.pressSec = Sec(now);
        cap.preEquipped = WasEquippedBefore(formID, cap.pressSec);
        {
            std::lock_guard lock(g_episodeMutex);
            for (const size_t k : g_episodes.OpenNeeds()) cap.open.push_back(static_cast<uint8_t>(k));
        }
        if (source == EquipSource::External && IsPausingMenuVia(via)) {
            std::lock_guard lock(g_menuMutex);
            const bool recent = g_menu.open ||
                std::chrono::duration<float, std::milli>(now - g_menu.closedAt).count() <= Config::MENU_CLOSE_INPUT_WINDOW_MS;
            if (g_menu.ctx && recent) {
                cap.ctx = g_menu.ctx;
                cap.ageMs = static_cast<float>((cap.pressSec - g_menu.ctx->tSec) * 1000.0);
                return cap;
            }
        }
        cap.ctx = BuildContext("press", {});
        return cap;
    }

    std::shared_ptr<const Decision> OnConfirmed(const EquipEvent& event, Clock::time_point selectedAt,
                                                std::string_view how, uint64_t rid)
    {
        const Outcome outcome = event.source == EquipSource::Hotkey  ? Outcome::Key
                              : event.source == EquipSource::Wheeler ? Outcome::Wheel
                                                                     : Outcome::Menu;
        Decision d = MakeDecision(outcome, event.loadGeneration);
        d.form = event.formID;
        d.name = FormName(event.formID);
        d.src = EquipSourceToString(event.source);
        d.via = event.via;
        d.caseLabel = event.attribution;
        d.how = how;
        d.kind = SelectionKindToString(event.kind);
        d.confirmMs = event.confirmMs;
        d.repeat = event.repeatPick;
        d.learned = true;
        d.ctx = event.v3.ctx;
        d.ctxAgeMs = event.v3.ageMs;
        d.open = event.v3.open;
        d.preEquipped = event.v3.preEquipped;
        d.rid = rid;   // 0.23.53: the v2 record's id
        if (!d.ctx) d.ctx = BuildContext("press", {});
        ResolveChosen(d, outcome != Outcome::Menu);
        AnswerEpisodes(event.v3.ctx ? event.v3.pressSec : Sec(selectedAt));
        auto logged = std::make_shared<const Decision>(d);   // R8.2: the ChoiceSubscriber's copy
        Queue(std::move(d));
        return logged;
    }

    void OnUnlearnedPick(RE::FormID formID, std::string via, std::string_view skip, std::string caseLabel)
    {
        if (formID == 0 || SelectionTracker::GetSingleton().IsPending(formID)) return;
        {
            std::lock_guard lock(g_pickMutex);
            for (const auto& p : g_picks) {
                if (p.form == formID) return;   // the same pick (both hands, a doubled event)
            }
        }
        PendingPick p;
        p.form = formID;
        p.skip = std::string(skip);
        p.caseLabel = std::move(caseLabel);
        p.at = Clock::now();
        const auto* form = RE::TESForm::LookupByID(formID);
        p.consumable = form && (form->Is(RE::FormType::AlchemyItem) || form->Is(RE::FormType::SoulGem));
        const float windowMs = p.consumable ? Config::CONSUMPTION_HUGINN_WINDOW_MS : Config::SELECTION_CONFIRM_MS;
        p.deadline = p.at + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<float, std::milli>(windowMs));
        p.capture = CaptureForPress(formID, EquipSource::External, via);
        p.via = std::move(via);
        logger::debug("[SelectionV3] pending (v3 only, {}) {:08X} '{}' via {}"sv, p.skip, formID, FormName(formID), p.via);
        std::lock_guard lock(g_pickMutex);
        for (const auto& q : g_picks) {
            if (q.form == formID) return;
        }
        g_picks.push_back(std::move(p));
    }

    bool OnConsumed(RE::FormID formID)
    {
        std::optional<PendingPick> hit;
        {
            std::lock_guard lock(g_pickMutex);
            for (auto it = g_picks.begin(); it != g_picks.end(); ++it) {
                if (it->form == formID && it->consumable) {
                    hit = std::move(*it);
                    g_picks.erase(it);
                    break;
                }
            }
        }
        if (!hit) return false;
        ConfirmPick(*hit, "consumed");
        return true;
    }

    void OnTrackerSelect(RE::FormID formID)
    {
        std::lock_guard lock(g_pickMutex);
        std::erase_if(g_picks, [formID](const PendingPick& p) { return p.form == formID; });
    }

    void OnLoadStarting()
    {
        g_loadInProgress.store(true, std::memory_order_release);
    }

    void OnLoadFinished()
    {
        g_loadInProgress.store(false, std::memory_order_release);
    }

    bool IsInventoryExtraReadable()
    {
        return ExtraListsReadable();
    }

    void Reset()
    {
        {
            std::lock_guard lock(g_episodeMutex);
            g_episodes.Reset();
            g_lastLapHold = Core::Needs::LapHold::kNone;
            g_lastLapHoldMenus.clear();
        }
        {
            // A load re-reads every open menu's flags into the debug log.
            std::lock_guard lock(g_menuSeenMutex);
            g_menuSeen.clear();
        }
        {
            std::lock_guard lock(g_pickMutex);
            g_picks.clear();
        }
        {
            std::lock_guard lock(g_menuMutex);
            g_menu = MenuVisit{};
        }
        {
            std::lock_guard lock(g_heldMutex);
            g_held.reset();
            g_heldAt = -1e300;
            g_heldDirty.store(true, std::memory_order_relaxed);
            g_instances.clear();   // dynamic enchantment IDs mean other things in another save
        }
        // Late catalog entries (player-made potions, spells no tome teaches):
        // an FF ID means another potion in another save (0.23.41).
        Effect::EffectCatalog::GetSingleton().ForgetLate();
        g_heldWarm.store(false, std::memory_order_relaxed);
        {
            std::lock_guard lock(g_handMutex);
            g_hands.fill(HandSnapshot{});
        }
        {
            std::lock_guard lock(g_tickMutex);
            g_tick = TickState{};
            // Until this session's first pipeline run, the cache holds the
            // previous save's candidates and page.
            g_runGate.Reset(PipelineStateCache::GetSingleton().Generation());
        }
    }

    Stats GetStats()
    {
        std::lock_guard lock(g_statsMutex);
        return g_stats;
    }

    std::filesystem::path FilePath()
    {
        return Writer::Get().Path();
    }

    bool Flush(std::chrono::milliseconds timeout)
    {
        return Writer::Get().Flush(timeout);
    }
}
