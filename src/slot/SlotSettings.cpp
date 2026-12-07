#include "SlotSettings.h"
#include "IniLoad.h"
#include <SimpleIni.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <set>
#include "SlotClassifier.h"
#include "core/ChallengerRule.h"
#include "candidate/CandidateTypes.h"
#include "core/SlotAllocCore.h"   // SeatOf: the page's wildcard key (R10)

namespace Huginn::Slot
{
    // Tripwire: a new SlotClassification needs a parse alias + ToIniString case
    // below (ParseClassification / ClassificationToIniString), else it can't be
    // configured from INI and round-trips to Regular.
    static_assert(SLOT_CLASSIFICATION_COUNT == 24,
        "SlotClassification changed — update ParseClassification and ClassificationToIniString");

    void SlotSettings::LoadFromIni(const CSimpleIniA& ini)
    {
        // Read page count
        size_t pageCount = static_cast<size_t>(ini.GetLongValue("Pages", "iPageCount", Defaults::PAGE_COUNT));
        pageCount = std::clamp(pageCount, size_t(1), MAX_PAGES);

        // Build configuration in a temporary vector for exception safety
        // This ensures m_pages remains valid if parsing fails partway through
        std::vector<PageConfig> newPages;
        newPages.reserve(pageCount);

        // Read each page configuration
        for (size_t p = 0; p < pageCount; ++p) {
            std::string pageSection = std::format("Page{}", p);
            PageConfig page;

            // Page name
            // Page 0 is the flagship "Huginn" page (Defaults::PAGE0_SLOTS).
            page.name = ini.GetValue(pageSection.c_str(), "sName",
                p == 0 ? "Huginn" : std::format("Page {}", p + 1).c_str());

            // Slot count for this page
            size_t slotCount = static_cast<size_t>(ini.GetLongValue(pageSection.c_str(), "iSlotCount",
                (p == 0) ? Defaults::SLOTS_PER_PAGE : 3));
            slotCount = std::clamp(slotCount, size_t(1), MAX_SLOTS_PER_PAGE);

            page.slots.reserve(slotCount);

            // Read each slot in this page
            for (size_t s = 0; s < slotCount; ++s) {
                std::string slotSection = std::format("Page{}.Slot{}", p, s);
                SlotConfig slot;

                // Get defaults for this slot
                if (p == 0 && s < std::size(Defaults::PAGE0_SLOTS)) {
                    const auto& def = Defaults::PAGE0_SLOTS[s];
                    slot.classification = def.classification;
                    slot.wildcardsEnabled = def.wildcardsEnabled;
                    slot.overrideFilter = def.overrideFilter;
                    slot.priority = def.priority;
                    slot.skipEquipped = def.skipEquipped;
                } else {
                    // Default for additional slots: Regular, descending priority
                    slot.classification = SlotClassification::Regular;
                    slot.wildcardsEnabled = true;
                    slot.overrideFilter = OverrideFilter::None;
                    slot.priority = static_cast<int8_t>(slotCount - s - 1);
                    slot.skipEquipped = true;
                }

                // Read from INI (section may not exist - uses defaults)
                const char* classStr = ini.GetValue(slotSection.c_str(), "sClassification",
                    ClassificationToIniString(slot.classification));
                slot.classification = ParseClassification(classStr);

                slot.wildcardsEnabled = ini.GetBoolValue(slotSection.c_str(), "bWildcardsEnabled",
                    slot.wildcardsEnabled);

                const char* overrideStr = ini.GetValue(slotSection.c_str(), "bOverridesEnabled",
                    OverrideFilterToIniString(slot.overrideFilter));
                slot.overrideFilter = ParseOverrideFilter(overrideStr);

                slot.priority = static_cast<int8_t>(ini.GetLongValue(slotSection.c_str(), "iPriority",
                    slot.priority));

                slot.skipEquipped = ini.GetBoolValue(slotSection.c_str(), "bSkipEquipped",
                    slot.skipEquipped);

                slot.remembrance = ini.GetBoolValue(slotSection.c_str(), "bRemembrance",
                    slot.remembrance);

                page.slots.push_back(slot);
            }

            // The slot the critical-health override lands in is an emergency
            // key: it takes no wildcards, whatever the INI says. Between
            // emergencies the shipped key 1 was handed an Axe, a Dagger and a
            // Sword as exploration picks (2026-09-27 20:40:48, 20:41:13,
            // 20:43:51). Found the way SlotAllocator places the override, so
            // the protected slot is the one it actually lands in
            // (/code-review #147): priority order, first slot that accepts a
            // health override AND whose classification takes the item (a
            // potion, or -- the spell fallback -- a restore spell), else the
            // first that accepts it at all. Both items are probed. Decided
            // here so every reader (fill, refill, hold, the wildcard-capable
            // count) agrees.
            {
                auto& slots = page.slots;
                std::vector<size_t> order(slots.size());
                std::iota(order.begin(), order.end(), size_t{ 0 });
                std::stable_sort(order.begin(), order.end(), [&slots](size_t a, size_t b) {
                    return slots[a].priority > slots[b].priority;
                });
                const auto acceptsHealth = [](OverrideFilter f) {
                    return f == OverrideFilter::HP || f == OverrideFilter::Any;
                };

                // R11: the probes are stated as the effect catalog would read
                // a healing potion and a self-cast restore spell
                // (core/CapFacets.h), not as classifier tags.
                Core::Facets::Subject potion;
                potion.source = Core::Facets::Source::Item;
                potion.known = true;
                potion.kind = Core::Effect::Kind::Potion;
                potion.facets.Add(Core::Facets::F::RestoreHealth);
                Core::Facets::Subject spell;
                spell.source = Core::Facets::Source::Spell;
                spell.known = true;
                spell.kind = Core::Effect::Kind::Spell;
                spell.facets.Add(Core::Facets::F::RestoreHealth);
                const std::array<Core::Facets::Subject, 2> probes{ potion, spell };

                std::set<size_t> landing;
                for (const auto& probe : probes) {
                    size_t firstAccepting = SIZE_MAX;
                    size_t firstMatching = SIZE_MAX;
                    for (const size_t s : order) {
                        if (!acceptsHealth(slots[s].overrideFilter)) continue;
                        if (firstAccepting == SIZE_MAX) firstAccepting = s;
                        if (Core::Facets::Matches(probe, slots[s].classification)) {
                            firstMatching = s;
                            break;
                        }
                    }
                    const size_t lands = firstMatching != SIZE_MAX ? firstMatching : firstAccepting;
                    if (lands != SIZE_MAX) landing.insert(lands);
                }
                for (const size_t s : landing) {
                    if (slots[s].wildcardsEnabled) {
                        slots[s].wildcardsEnabled = false;
                        SKSE::log::info("[SlotSettings] Page{}.Slot{} hosts health overrides: wildcards off"sv, p, s);
                    }
                }
            }

            newPages.push_back(std::move(page));

            // Log page summary. The `w` flag and the wildcard key are not
            // cosmetic: R10 gives each page ONE wildcard key, the last key in
            // fill order with bWildcardsEnabled and never the first
            // (Core::SlotAlloc::SeatOf, SlotAllocator::GetWildcardSeat), so this
            // line is the only place that says which key it is -- or that the
            // page has none, which is otherwise indistinguishable from a page
            // that is merely unlucky.
            std::string slotSummary;
            std::vector<Core::SlotAlloc::SlotRec> seatRecs;
            for (size_t s = 0; s < newPages.back().slots.size(); ++s) {
                const auto& slot = newPages.back().slots[s];
                Core::SlotAlloc::SlotRec rec;
                rec.wildcardsEnabled = slot.wildcardsEnabled;
                rec.priority = slot.priority;
                seatRecs.push_back(rec);
                if (s > 0) slotSummary += "|";
                // `:r0` only when remembrance is off: it is on by default,
                // and the common line stays as it was.
                slotSummary += std::format("{}:p{}:o{}:w{}{}",
                    SlotClassificationToString(slot.classification),
                    slot.priority,
                    OverrideFilterToString(slot.overrideFilter),
                    slot.wildcardsEnabled ? 1 : 0,
                    slot.remembrance ? "" : ":r0");
            }
            const size_t seat = Core::SlotAlloc::SeatOf(seatRecs);
            SKSE::log::info("[SlotSettings] Page {} '{}': {} slots, {} [{}]"sv,
                p, newPages.back().name, newPages.back().slots.size(),
                seat == Core::SlotAlloc::npos ? std::string("no wildcard key") : std::format("wildcard key {}", seat + 1),
                slotSummary);
        }

        // Slot-position stickiness. Read here rather than in the SlotLocker
        // loader (see KeepSlotPositions) so every allocation path picks it up
        // from the config snapshot it already takes.
        const bool keepPositions = ini.GetBoolValue("SlotLocker", "bKeepSlotPositions", true);
        m_keepSlotPositions.store(keepPositions, std::memory_order_release);
        SKSE::log::info("[SlotSettings] Keep slot positions: {}"sv, keepPositions ? "on" : "off");

        const bool hold = ini.GetBoolValue("SlotLocker", "bHoldSeatedItems", true);
        // A NaN passes std::clamp untouched (fChallengerMargin = nan): read as
        // the default instead, here and for the other two below. std::isfinite
        // sends +-inf to the default too: fChallengerMargin = inf used to clamp
        // to 10 and now reads as 0.5.
        auto finiteOr = [](double v, double fallback) { return std::isfinite(v) ? v : fallback; };
        const float margin = std::clamp(
            static_cast<float>(finiteOr(ini.GetDoubleValue("SlotLocker", "fChallengerMargin", 0.5), 0.5)), 0.0f, 10.0f);
        m_holdSeatedItems.store(hold, std::memory_order_release);
        m_challengerMargin.store(margin, std::memory_order_release);
        // R9: the Bayesian challenger rule. Out-of-range values clamp to the
        // rule's own range (core/ChallengerRule.h): tau below 0.5 would let a
        // probably-worse item in and break the no-swap-back argument.
        const float confidence = static_cast<float>(std::clamp(
            finiteOr(ini.GetDoubleValue("SlotLocker", "fChallengerConfidence", 0.8), 0.8),
            Core::Challenger::kMinConfidence, Core::Challenger::kMaxConfidence));
        const float minGap = static_cast<float>(Core::Challenger::ClampMinGap(
            ini.GetDoubleValue("SlotLocker", "fChallengerMinGap", 0.0)));
        m_challengerConfidence.store(confidence, std::memory_order_release);
        m_challengerMinGap.store(minGap, std::memory_order_release);
        // 0.24.13: the hold and the combat upsert ask every challenger in rank
        // order (the first past the line wins), or the best one only.
        const bool testAll = ini.GetBoolValue("SlotLocker", "bTestAllChallengers", false);
        m_testAllChallengers.store(testAll, std::memory_order_release);
        SKSE::log::info("[SlotSettings] Hold seated items: {} (challenger rule: P(better) > {:.3f}, z {:.3f}, ln m {:.3f}, "
                        "asks {}; rows without a belief: margin {:.0f}%)"sv,
            hold ? "on" : "off", confidence, Core::Challenger::ZForConfidence(confidence), minGap,
            testAll ? "every challenger in rank order" : "the best challenger", margin * 100.0f);

        const bool returnHome = ini.GetBoolValue("SlotLocker", "bReturnToHomeKey", true);
        const float homeMemorySec = std::clamp(
            static_cast<float>(finiteOr(ini.GetDoubleValue("SlotLocker", "fHomeKeyMemorySec", 60.0), 60.0)), 0.0f, 600.0f);
        m_returnToHomeKey.store(returnHome, std::memory_order_release);
        m_homeKeyMemorySec.store(homeMemorySec, std::memory_order_release);
        SKSE::log::info("[SlotSettings] Home keys: {} (an item back within {:.0f}s takes its key back)"sv,
            returnHome && homeMemorySec > 0.0f ? "on" : "off", homeMemorySec);

        const float classDiscount = std::clamp(
            static_cast<float>(finiteOr(ini.GetDoubleValue("SlotLocker", "fClassRepeatDiscount", 0.5), 0.5)), 0.0f, 1.0f);
        const auto classFree = static_cast<uint32_t>(std::clamp(
            ini.GetLongValue("SlotLocker", "iClassFreeSlots", 3), 1L, static_cast<long>(MAX_SLOTS_PER_PAGE)));
        m_classRepeatDiscount.store(classDiscount, std::memory_order_release);
        m_classFreeSlots.store(classFree, std::memory_order_release);
        if (classDiscount < 1.0f) {
            SKSE::log::info("[SlotSettings] Class cap: on Regular keys, items of one slot class past the first {} at x{:.2f} each"sv,
                classFree, classDiscount);
        } else {
            SKSE::log::info("[SlotSettings] Class cap: off"sv);
        }

        // 0.24.61: the effect repeat discount (core/EffectRepeat.h).
        const bool effectOn = ini.GetBoolValue("SlotLocker", "bEffectRepeatDiscount", Core::EffectRepeat::kDefaultOn);
        const float effectDiscount = std::clamp(static_cast<float>(finiteOr(
            ini.GetDoubleValue("SlotLocker", "fEffectRepeatDiscount", Core::EffectRepeat::kDefaultDiscount),
            Core::EffectRepeat::kDefaultDiscount)), 0.0f, 1.0f);
        const auto effectFree = static_cast<uint32_t>(std::clamp(
            ini.GetLongValue("SlotLocker", "iEffectFreeSlots", static_cast<long>(Core::EffectRepeat::kDefaultFree)),
            1L, static_cast<long>(MAX_SLOTS_PER_PAGE)));
        m_effectRepeatOn.store(effectOn, std::memory_order_release);
        m_effectRepeatDiscount.store(effectDiscount, std::memory_order_release);
        m_effectFreeSlots.store(effectFree, std::memory_order_release);
        if (effectOn && effectDiscount < 1.0f) {
            SKSE::log::info("[SlotSettings] Effect repeat discount: on Regular keys, the best {} of each kind and "
                            "effect at full score, each one past that at x{:.2f} ({:+.3f} on mu); summons exempt"sv,
                effectFree, effectDiscount,
                effectDiscount > 0.0f ? std::log(static_cast<double>(effectDiscount))
                                      : -std::numeric_limits<double>::infinity());
        } else {
            SKSE::log::info("[SlotSettings] Effect repeat discount: off"sv);
        }

        const float remembranceMs = std::max(0.0f,
            static_cast<float>(ini.GetDoubleValue("SlotLocker", "fRemembranceDurationMs", 15000.0)));
        m_remembranceDurationMs.store(remembranceMs, std::memory_order_release);
        const float mismatchMs = std::max(0.0f,
            static_cast<float>(ini.GetDoubleValue("SlotLocker", "fRemembranceMismatchDurationMs", 5000.0)));
        m_remembranceMismatchMs.store(mismatchMs, std::memory_order_release);
        SKSE::log::info("[SlotSettings] Remembrance: {} ({:.0f}s when it does not fit the key's class)"sv,
            remembranceMs > 0.0f ? std::format("{:.0f}s", remembranceMs / 1000.0f) : std::string("off"),
            mismatchMs / 1000.0f);

        {
            std::string target = ini.GetValue("SlotLocker", "sRemembranceTarget", "Pressed");
            std::transform(target.begin(), target.end(), target.begin(), ::tolower);
            const bool toJob = target == "job";
            if (!toJob && target != "pressed") {
                SKSE::log::warn("[SlotSettings] Unknown sRemembranceTarget '{}', using Pressed"sv, target);
            }
            m_remembranceToJobKey.store(toJob, std::memory_order_release);
            SKSE::log::info("[SlotSettings] Remembrance target: {}"sv,
                toJob ? "the key whose class fits (Job)" : "the key you pressed (Pressed)");
        }

        const bool pullFromRegular = ini.GetBoolValue("SlotLocker", "bFillJobKeysFromRegular", false);
        m_fillJobKeysFromRegular.store(pullFromRegular, std::memory_order_release);
        SKSE::log::info("[SlotSettings] Fill empty job keys from Regular keys: {}"sv,
            pullFromRegular ? "on" : "off");

        // Churn guards (0.23.37): press grace and the bucket hysteresis. Read here with the rest of [SlotLocker] so `hg reload`
        // and dMenu pick them up with the layout; the consumers (EquipManager,
        // PipelineCoordinator -> StateEvaluator) read the atomics on every use.
        const float graceMs = std::clamp(
            static_cast<float>(finiteOr(ini.GetDoubleValue("SlotLocker", "fPressGraceMs", 600.0), 600.0)), 0.0f, 2000.0f);
        const float vitalBand = std::clamp(
            static_cast<float>(finiteOr(ini.GetDoubleValue("SlotLocker", "fVitalBucketHysteresis", 0.03), 0.03)), 0.0f, 0.1f);
        const float distanceBand = std::clamp(
            static_cast<float>(finiteOr(ini.GetDoubleValue("SlotLocker", "fDistanceBucketHysteresis", 0.1), 0.1)), 0.0f, 0.5f);
        m_pressGraceMs.store(graceMs, std::memory_order_release);
        m_vitalBucketHysteresis.store(vitalBand, std::memory_order_release);
        m_distanceBucketHysteresis.store(distanceBand, std::memory_order_release);
        SKSE::log::info("[SlotSettings] Press grace: {}"sv,
            graceMs > 0.0f ? std::format("{:.0f}ms", graceMs) : std::string("off"));
        SKSE::log::info("[SlotSettings] Bucket hysteresis: vitals {:.1f} points (on recovery), distance {:.0f}%"sv,
            vitalBand * 100.0f, distanceBand * 100.0f);

        // Parsing succeeded - commit the new configuration under exclusive lock
        size_t committedCount;
        {
            std::unique_lock lock(m_mutex);
            m_pages = std::move(newPages);
            committedCount = m_pages.size();
        }
        m_generation.fetch_add(1, std::memory_order_release);
        SKSE::log::info("[SlotSettings] Loaded {} page(s)"sv, committedCount);
    }

    void SlotSettings::ResetToDefaults()
    {
        size_t slotCount;
        {
            std::unique_lock lock(m_mutex);
            m_pages.clear();
            m_pages.push_back(CreateDefaultPage(0));
            slotCount = m_pages[0].slots.size();
        }
        m_keepSlotPositions.store(true, std::memory_order_release);
        m_holdSeatedItems.store(true, std::memory_order_release);
        m_challengerMargin.store(0.5f, std::memory_order_release);
        m_challengerConfidence.store(0.8f, std::memory_order_release);
        m_challengerMinGap.store(0.0f, std::memory_order_release);
        m_testAllChallengers.store(false, std::memory_order_release);
        m_returnToHomeKey.store(true, std::memory_order_release);
        m_homeKeyMemorySec.store(60.0f, std::memory_order_release);
        m_classRepeatDiscount.store(0.5f, std::memory_order_release);
        m_classFreeSlots.store(3, std::memory_order_release);
        m_effectRepeatOn.store(Core::EffectRepeat::kDefaultOn, std::memory_order_release);
        m_effectRepeatDiscount.store(Core::EffectRepeat::kDefaultDiscount, std::memory_order_release);
        m_effectFreeSlots.store(Core::EffectRepeat::kDefaultFree, std::memory_order_release);
        // The Remembrance and fill-job keys: LoadFromIni's fallbacks.
        m_remembranceDurationMs.store(15000.0f, std::memory_order_release);
        m_remembranceMismatchMs.store(5000.0f, std::memory_order_release);
        m_remembranceToJobKey.store(false, std::memory_order_release);
        m_fillJobKeysFromRegular.store(false, std::memory_order_release);
        m_pressGraceMs.store(600.0f, std::memory_order_release);
        m_vitalBucketHysteresis.store(0.03f, std::memory_order_release);
        m_distanceBucketHysteresis.store(0.1f, std::memory_order_release);
        m_generation.fetch_add(1, std::memory_order_release);
        SKSE::log::info("[SlotSettings] Reset to defaults (1 page, {} slots)"sv, slotCount);
    }

    size_t SlotSettings::GetPageCount() const
    {
        std::shared_lock lock(m_mutex);
        return m_pages.size();
    }

    PageConfig SlotSettings::GetPage(size_t pageIndex) const
    {
        std::shared_lock lock(m_mutex);
        if (pageIndex >= m_pages.size()) {
            SKSE::log::warn("[SlotSettings] Page {} out of range (max {})"sv,
                pageIndex, m_pages.size() - 1);
            return m_pages.empty() ? PageConfig{} : m_pages[0];
        }
        return m_pages[pageIndex];
    }

    std::vector<SlotConfig> SlotSettings::GetSlotConfigs(size_t pageIndex) const
    {
        std::shared_lock lock(m_mutex);
        if (pageIndex >= m_pages.size()) {
            return m_pages.empty() ? std::vector<SlotConfig>{} : m_pages[0].slots;
        }
        return m_pages[pageIndex].slots;
    }

    std::string SlotSettings::GetPageName(size_t pageIndex) const
    {
        std::shared_lock lock(m_mutex);
        if (pageIndex >= m_pages.size()) {
            return "Page";
        }
        return m_pages[pageIndex].name;
    }

    std::vector<PageConfig> SlotSettings::GetAllPages() const
    {
        std::shared_lock lock(m_mutex);
        return m_pages;
    }

    PageConfig SlotSettings::CreateDefaultPage(size_t pageIndex)
    {
        PageConfig page;
        page.name = pageIndex == 0 ? std::string("Huginn") : std::format("Page {}", pageIndex + 1);

        if (pageIndex == 0) {
            // First page uses full defaults
            page.slots.reserve(Defaults::SLOTS_PER_PAGE);
            for (size_t s = 0; s < Defaults::SLOTS_PER_PAGE; ++s) {
                const auto& def = Defaults::PAGE0_SLOTS[s];
                page.slots.push_back({
                    .classification = def.classification,
                    .wildcardsEnabled = def.wildcardsEnabled,
                    .overrideFilter = def.overrideFilter,
                    .skipEquipped = def.skipEquipped,
                    .priority = def.priority
                });
            }
        } else {
            // Additional pages get 3 Regular slots
            page.slots.reserve(3);
            for (size_t s = 0; s < 3; ++s) {
                page.slots.push_back({
                    .classification = SlotClassification::Regular,
                    .wildcardsEnabled = true,
                    .overrideFilter = OverrideFilter::None,
                    .skipEquipped = true,
                    .priority = static_cast<int8_t>(2 - s)
                });
            }
        }

        return page;
    }

    SlotClassification SlotSettings::ParseClassification(const std::string& str)
    {
        // Case-insensitive comparison
        std::string lower = str;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);

        if (lower == "damageany" || lower == "damage") return SlotClassification::DamageAny;
        if (lower == "damagemagic" || lower == "magicdamage" || lower == "attackmagic") return SlotClassification::DamageMagic;
        if (lower == "poisonsany" || lower == "poisons" || lower == "poison") return SlotClassification::PoisonsAny;
        if (lower == "healingany" || lower == "healing") return SlotClassification::HealingAny;
        if (lower == "buffsany" || lower == "buffs" || lower == "buff") return SlotClassification::BuffsAny;
        if (lower == "defensiveany" || lower == "defensive") return SlotClassification::DefensiveAny;
        if (lower == "summonsany" || lower == "summons" || lower == "summon") return SlotClassification::SummonsAny;
        if (lower == "utility") return SlotClassification::Utility;
        if (lower == "potionsany" || lower == "potions" || lower == "potion") return SlotClassification::PotionsAny;
        if (lower == "scrollsany" || lower == "scrolls" || lower == "scroll") return SlotClassification::ScrollsAny;
        if (lower == "spellsany" || lower == "spells" || lower == "spell") return SlotClassification::SpellsAny;
        if (lower == "spellsdestruction" || lower == "destruction") return SlotClassification::SpellsDestruction;
        if (lower == "spellsrestoration" || lower == "restoration") return SlotClassification::SpellsRestoration;
        if (lower == "spellsconjuration" || lower == "conjuration") return SlotClassification::SpellsConjuration;
        if (lower == "spellsillusion" || lower == "illusion") return SlotClassification::SpellsIllusion;
        if (lower == "spellsalteration" || lower == "alteration") return SlotClassification::SpellsAlteration;
        if (lower == "weaponsany" || lower == "weapons" || lower == "weapon") return SlotClassification::WeaponsAny;
        if (lower == "weaponsmelee" || lower == "melee") return SlotClassification::WeaponsMelee;
        if (lower == "weaponsranged" || lower == "ranged") return SlotClassification::WeaponsRanged;
        if (lower == "foodany" || lower == "food") return SlotClassification::FoodAny;
        if (lower == "narcoticsany" || lower == "narcotics" || lower == "narcotic") return SlotClassification::NarcoticsAny;
        if (lower == "ammoany" || lower == "ammo" || lower == "ammunition") return SlotClassification::AmmoAny;
        if (lower == "apparelany" || lower == "apparel" || lower == "armor") return SlotClassification::ApparelAny;
        if (lower == "regular" || lower == "any" || lower == "all") return SlotClassification::Regular;

        // Parse error - log and default to Regular (open slot)
        SKSE::log::warn("[SlotSettings] Unknown classification '{}', defaulting to Regular"sv, str);
        return SlotClassification::Regular;
    }

    const char* SlotSettings::ClassificationToIniString(SlotClassification c)
    {
        switch (c) {
            case SlotClassification::DamageAny:   return "DamageAny";
            case SlotClassification::DamageMagic: return "DamageMagic";
            case SlotClassification::PoisonsAny:  return "PoisonsAny";
            case SlotClassification::HealingAny:  return "HealingAny";
            case SlotClassification::BuffsAny:    return "BuffsAny";
            case SlotClassification::DefensiveAny: return "DefensiveAny";
            case SlotClassification::SummonsAny:  return "SummonsAny";
            case SlotClassification::Utility:     return "Utility";
            case SlotClassification::PotionsAny:  return "PotionsAny";
            case SlotClassification::ScrollsAny:  return "ScrollsAny";
            case SlotClassification::SpellsAny:   return "SpellsAny";
            case SlotClassification::SpellsDestruction: return "SpellsDestruction";
            case SlotClassification::SpellsRestoration: return "SpellsRestoration";
            case SlotClassification::SpellsConjuration: return "SpellsConjuration";
            case SlotClassification::SpellsIllusion:    return "SpellsIllusion";
            case SlotClassification::SpellsAlteration:  return "SpellsAlteration";
            case SlotClassification::WeaponsAny:   return "WeaponsAny";
            case SlotClassification::WeaponsMelee: return "WeaponsMelee";
            case SlotClassification::WeaponsRanged: return "WeaponsRanged";
            case SlotClassification::FoodAny:      return "FoodAny";
            case SlotClassification::NarcoticsAny: return "NarcoticsAny";
            case SlotClassification::AmmoAny:      return "AmmoAny";
            case SlotClassification::ApparelAny:   return "ApparelAny";
            case SlotClassification::Regular:      return "Regular";
            default:                              return "Regular";
        }
    }

    OverrideFilter SlotSettings::ParseOverrideFilter(const std::string& str)
    {
        std::string lower = str;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);

        if (lower == "true" || lower == "any" || lower == "all") return OverrideFilter::Any;
        if (lower == "false" || lower == "none" || lower == "off") return OverrideFilter::None;
        if (lower == "hp" || lower == "health") return OverrideFilter::HP;
        if (lower == "mp" || lower == "magicka" || lower == "mana") return OverrideFilter::MP;
        if (lower == "sp" || lower == "stamina") return OverrideFilter::SP;
        if (lower == "other" || lower == "misc") return OverrideFilter::Other;

        SKSE::log::warn("[SlotSettings] Unknown override filter '{}', defaulting to Any"sv, str);
        return OverrideFilter::Any;
    }

    const char* SlotSettings::OverrideFilterToIniString(OverrideFilter f)
    {
        switch (f) {
            case OverrideFilter::None: return "false";
            case OverrideFilter::Any:  return "true";
            case OverrideFilter::HP:   return "HP";
            case OverrideFilter::MP:   return "MP";
            case OverrideFilter::SP:   return "SP";
            case OverrideFilter::Other: return "Other";
            default:                   return "true";
        }
    }

}  // namespace Huginn::Slot
