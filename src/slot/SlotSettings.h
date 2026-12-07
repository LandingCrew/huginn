#pragma once

#include "SlotConfig.h"
#include "core/EffectRepeat.h"
#include <SimpleIni.h>
#include <atomic>
#include <filesystem>
#include <shared_mutex>
#include <vector>
#include <string>

namespace Huginn::Slot
{
    // =============================================================================
    // CONSTANTS
    // =============================================================================

    inline constexpr size_t MAX_PAGES = 10;
    inline constexpr size_t MAX_SLOTS_PER_PAGE = 10;

    // =============================================================================
    // PAGE CONFIGURATION
    // =============================================================================

    struct PageConfig
    {
        std::string name = "Page";
        std::vector<SlotConfig> slots;
    };

    // =============================================================================
    // SLOT SETTINGS - INI-based multi-page configuration
    // =============================================================================
    // Loads slot layout from Huginn.ini [Pages], [PageN], [PageN.SlotM] sections.
    // Falls back to defaults if INI is missing or invalid.
    //
    // Example INI:
    //   [Pages]
    //   iPageCount=2
    //
    //   [Page0]
    //   sName=Combat
    //   iSlotCount=3
    //
    //   [Page0.Slot0]
    //   sClassification=DamageAny
    //   bWildcardsEnabled=true
    //   bOverridesEnabled=true
    //   iPriority=2
    // =============================================================================

    class SlotSettings
    {
    public:
        static SlotSettings& GetSingleton()
        {
            static SlotSettings instance;
            return instance;
        }

        /// Load the page layout and the [SlotLocker] keys read here from the
        /// parsed main INI (Settings::LoadMainIni, over the shipped Huginn.ini,
        /// whose layout -- its [Pages] -- is the default).
        void LoadFromIni(const CSimpleIniA& ini);

        /// The state before the first load (the constructor): one page of the
        /// compiled-in PAGE0_SLOTS. Not the shipped defaults -- those are the
        /// shipped Huginn.ini, which every load reads under the player's file,
        /// and which dMenu's Reset to Defaults loads.
        void ResetToDefaults();

        /// Get page count
        [[nodiscard]] size_t GetPageCount() const;

        /// Get a specific page configuration (returns copy for thread safety)
        [[nodiscard]] PageConfig GetPage(size_t pageIndex) const;

        /// Get slot configs for a specific page (returns copy for thread safety)
        [[nodiscard]] std::vector<SlotConfig> GetSlotConfigs(size_t pageIndex) const;

        /// Get page name (returns copy for thread safety)
        [[nodiscard]] std::string GetPageName(size_t pageIndex) const;

        /// Get all pages (returns copy for thread safety)
        [[nodiscard]] std::vector<PageConfig> GetAllPages() const;

        /// Whether an item that is still recommended should keep the slot it
        /// was in, instead of being re-seated by rank every pass.
        ///
        /// Read from `[SlotLocker] bKeepSlotPositions`, which is a section this
        /// class otherwise has nothing to do with. It lives there because it is
        /// the same concern the rest of that section configures -- stability of
        /// what the player is looking at -- and because SlotSettings is the one
        /// thing every allocation path already consults, so it hot-reloads with
        /// the layout and needs no second wiring.
        [[nodiscard]] bool KeepSlotPositions() const noexcept
        {
            return m_keepSlotPositions.load(std::memory_order_acquire);
        }

        /// Whether an item still on screen holds its slot against newcomers
        /// until one beats it by ChallengerMargin(). Needs KeepSlotPositions:
        /// "its slot" is its seat. `[SlotLocker] bHoldSeatedItems`.
        [[nodiscard]] bool HoldSeatedItems() const noexcept
        {
            return m_holdSeatedItems.load(std::memory_order_acquire);
        }

        /// How much better, as a fraction, a challenger must score than the
        /// item holding a slot to take it: 0.5 = 50% better.
        /// `[SlotLocker] fChallengerMargin`.
        [[nodiscard]] float ChallengerMargin() const noexcept
        {
            return m_challengerMargin.load(std::memory_order_acquire);
        }

        /// R9, the Bayesian challenger rule (core/ChallengerRule.h): the
        /// posterior probability tau that a challenger must beat the holder
        /// with, mu_c - mu_i > ln m + Phi^-1(tau) sigma_Delta. 0.5-0.999.
        /// Rules the hold whenever the scorer's beliefs are known (the choice
        /// ranking); ChallengerMargin() rules it only for a row without a
        /// belief (a remembered-only row).
        /// `[SlotLocker] fChallengerConfidence`.
        [[nodiscard]] float ChallengerConfidence() const noexcept
        {
            return m_challengerConfidence.load(std::memory_order_acquire);
        }

        /// R9: the rule's minimum gap ln m, in score units (log-odds). 0 =
        /// confidence alone (doc 9's m = 1). 0-5. `[SlotLocker] fChallengerMinGap`.
        [[nodiscard]] float ChallengerMinGap() const noexcept
        {
            return m_challengerMinGap.load(std::memory_order_acquire);
        }

        /// 0.24.13: the hold and the combat upsert ask a key's challengers in
        /// rank order, the first that clears the challenger rule's line taking
        /// the key; false (default) asks the best one only. Only the rule (the
        /// choice ranking) tells the two apart. `[SlotLocker] bTestAllChallengers`.
        [[nodiscard]] bool TestAllChallengers() const noexcept
        {
            return m_testAllChallengers.load(std::memory_order_acquire);
        }

        /// Home keys: an item back on the page within HomeKeyMemorySec() of
        /// leaving a slot takes that slot back from whatever filled the gap
        /// (SlotAllocator::ApplySeating). Needs KeepSlotPositions.
        /// `[SlotLocker] bReturnToHomeKey`, `fHomeKeyMemorySec`. The memory is
        /// kept, and returns counted, with the switch off too.
        [[nodiscard]] bool ReturnToHomeKey() const noexcept
        {
            return m_returnToHomeKey.load(std::memory_order_acquire);
        }
        [[nodiscard]] float HomeKeyMemorySec() const noexcept
        {
            return m_homeKeyMemorySec.load(std::memory_order_acquire);
        }

        /// The per-class soft cap on Regular keys (SlotClassCap.h): items of one class
        /// past the first ClassFreeSlots() compete at x ClassRepeatDiscount() each.
        /// 1.0 = off. `[SlotLocker] fClassRepeatDiscount`, `iClassFreeSlots`.
        [[nodiscard]] float ClassRepeatDiscount() const noexcept
        {
            return m_classRepeatDiscount.load(std::memory_order_acquire);
        }
        [[nodiscard]] uint32_t ClassFreeSlots() const noexcept
        {
            return m_classFreeSlots.load(std::memory_order_acquire);
        }

        /// 0.24.61, the effect repeat discount (core/EffectRepeat.h): on a
        /// Regular key, an item with EffectFreeSlots() items of its kind and
        /// primary effect standing ahead of it in that cluster's order (the
        /// page's leader map) competes at x EffectRepeatDiscount() per item
        /// past that. `[SlotLocker]
        /// bEffectRepeatDiscount`, `fEffectRepeatDiscount` (1.0 = off too),
        /// `iEffectFreeSlots`. Read by every allocation: `hg reload` and dMenu
        /// apply it at once.
        [[nodiscard]] bool EffectRepeatOn() const noexcept
        {
            return m_effectRepeatOn.load(std::memory_order_acquire);
        }
        [[nodiscard]] float EffectRepeatDiscount() const noexcept
        {
            return m_effectRepeatDiscount.load(std::memory_order_acquire);
        }
        [[nodiscard]] uint32_t EffectFreeSlots() const noexcept
        {
            return m_effectFreeSlots.load(std::memory_order_acquire);
        }

        /// How long a slot holds what pressing it took off (Remembrance.h), in
        /// ms; 0 = off everywhere. `[SlotLocker] fRemembranceDurationMs`. The
        /// per-slot switch is SlotConfig::remembrance (`bRemembrance`).
        [[nodiscard]] float RemembranceDurationMs() const noexcept
        {
            return m_remembranceDurationMs.load(std::memory_order_acquire);
        }

        /// Cap on a Remembrance hold whose item does not fit the pressed key's
        /// class (a dagger on an attack-magic key): it still shows there, but
        /// briefly. `[SlotLocker] fRemembranceMismatchDurationMs`.
        [[nodiscard]] float RemembranceMismatchDurationMs() const noexcept
        {
            return m_remembranceMismatchMs.load(std::memory_order_acquire);
        }

        /// Where a remembered item that does not fit the pressed key goes.
        /// false (`sRemembranceTarget = Pressed`, default): the pressed key,
        /// capped at RemembranceMismatchDurationMs. true (`Job`): the first
        /// empty swap-back key whose class accepts it, else the pressed key.
        [[nodiscard]] bool RemembranceToJobKey() const noexcept
        {
            return m_remembranceToJobKey.load(std::memory_order_acquire);
        }

        /// Whether a key with a class that would otherwise be BLANK takes a
        /// matching item from a Regular key (the bow moves from an "anything"
        /// key to the empty Weapon key). Off by default: the slot hold wins,
        /// and the item stays put. `[SlotLocker] bFillJobKeysFromRegular`.
        [[nodiscard]] bool FillJobKeysFromRegular() const noexcept
        {
            return m_fillJobKeysFromRegular.load(std::memory_order_acquire);
        }

        /// Press grace, in ms (core/PressGrace.h): a hotkey pressed less than
        /// this long after its key's shown item changed acts on the item shown
        /// before the change, if that item is still usable. 0 = off.
        /// `[SlotLocker] fPressGraceMs`, 0-2000.
        [[nodiscard]] float PressGraceMs() const noexcept
        {
            return m_pressGraceMs.load(std::memory_order_acquire);
        }

        /// Hysteresis on the HP/MP/SP level buckets, as a fraction of the
        /// maximum (0.03 = 3 percentage points): a recovering vital moves up a
        /// bucket only that far past the boundary; one falling from above a
        /// boundary moves at the boundary itself, a re-fall inside the band is
        /// no new change (core/BucketHysteresis.h). 0 = off.
        /// `[SlotLocker] fVitalBucketHysteresis`, 0-0.1.
        [[nodiscard]] float VitalBucketHysteresis() const noexcept
        {
            return m_vitalBucketHysteresis.load(std::memory_order_acquire);
        }

        /// Hysteresis on the closest-enemy distance band, as a fraction of the
        /// boundary distance (0.1 = 10%, both ways). 0 = off.
        /// `[SlotLocker] fDistanceBucketHysteresis`, 0-0.5.
        [[nodiscard]] float DistanceBucketHysteresis() const noexcept
        {
            return m_distanceBucketHysteresis.load(std::memory_order_acquire);
        }

        /// Monotonic generation counter — bumped on every config change
        /// (LoadFromIni / ResetToDefaults). Consumers can cache config copies
        /// and cheaply detect staleness without re-copying every access.
        [[nodiscard]] uint32_t GetGeneration() const noexcept
        {
            return m_generation.load(std::memory_order_acquire);
        }

#ifndef NDEBUG
        /// Tests only (the slot capture, SlotCapture.cpp): set the [SlotLocker]
        /// values the allocation reads, as an `hg reload` would, without the
        /// INI. Called from SlotCapture's SKSE tasks, not the update loop's
        /// thread; each value is its own atomic, so a real allocation running
        /// meanwhile may read a mix of old and new values (test mode only).
        /// Restore with the values read before.
        void ApplyAllocSettingsForTest(bool keepSlotPositions, bool holdSeatedItems, float challengerMargin,
            bool fillJobKeysFromRegular, float classDiscount, uint32_t classFree, float homeKeyMemorySec,
            bool returnToHomeKey, bool remembranceToJob) noexcept
        {
            m_keepSlotPositions.store(keepSlotPositions, std::memory_order_release);
            m_holdSeatedItems.store(holdSeatedItems, std::memory_order_release);
            m_challengerMargin.store(challengerMargin, std::memory_order_release);
            m_fillJobKeysFromRegular.store(fillJobKeysFromRegular, std::memory_order_release);
            m_classRepeatDiscount.store(classDiscount, std::memory_order_release);
            m_classFreeSlots.store(classFree, std::memory_order_release);
            m_homeKeyMemorySec.store(homeKeyMemorySec, std::memory_order_release);
            m_returnToHomeKey.store(returnToHomeKey, std::memory_order_release);
            m_remembranceToJobKey.store(remembranceToJob, std::memory_order_release);
        }
#endif

    private:
        SlotSettings() { ResetToDefaults(); }

        mutable std::shared_mutex m_mutex;
        std::vector<PageConfig> m_pages;
        std::atomic<uint32_t> m_generation{0};
        std::atomic<bool> m_keepSlotPositions{true};
        std::atomic<bool> m_holdSeatedItems{true};
        std::atomic<float> m_challengerMargin{0.5f};
        std::atomic<float> m_challengerConfidence{0.8f};   // R9
        std::atomic<float> m_challengerMinGap{0.0f};       // R9
        std::atomic<bool> m_testAllChallengers{false};     // 0.24.13
        std::atomic<bool> m_returnToHomeKey{true};
        std::atomic<float> m_homeKeyMemorySec{60.0f};
        std::atomic<float> m_classRepeatDiscount{0.5f};
        std::atomic<uint32_t> m_classFreeSlots{3};
        std::atomic<bool> m_effectRepeatOn{Core::EffectRepeat::kDefaultOn};             // 0.24.61
        std::atomic<float> m_effectRepeatDiscount{Core::EffectRepeat::kDefaultDiscount};
        std::atomic<uint32_t> m_effectFreeSlots{Core::EffectRepeat::kDefaultFree};
        std::atomic<float> m_remembranceDurationMs{15000.0f};
        std::atomic<float> m_remembranceMismatchMs{5000.0f};
        std::atomic<bool> m_fillJobKeysFromRegular{false};
        std::atomic<bool> m_remembranceToJobKey{false};
        std::atomic<float> m_pressGraceMs{600.0f};
        std::atomic<float> m_vitalBucketHysteresis{0.03f};
        std::atomic<float> m_distanceBucketHysteresis{0.1f};

        /// Parse classification string to enum (logs warning on error, returns Regular)
        [[nodiscard]] static SlotClassification ParseClassification(const std::string& str);

        /// Classification enum to string (for INI writing/logging)
        [[nodiscard]] static const char* ClassificationToIniString(SlotClassification c);

        /// Parse override filter string (supports true/false for backward compat + HP/MP/SP)
        [[nodiscard]] static OverrideFilter ParseOverrideFilter(const std::string& str);

        /// Override filter to INI string (true/false for backward compat)
        [[nodiscard]] static const char* OverrideFilterToIniString(OverrideFilter f);

        /// Create default page configuration
        [[nodiscard]] static PageConfig CreateDefaultPage(size_t pageIndex);
    };

    // =============================================================================
    // DEFAULT CONFIGURATION
    // =============================================================================

    namespace Defaults
    {
        inline constexpr size_t PAGE_COUNT = 1;
        inline constexpr size_t SLOTS_PER_PAGE = 8;

        // Default slot configurations for Page 0
        struct SlotDefault
        {
            SlotClassification classification;
            bool wildcardsEnabled;
            OverrideFilter overrideFilter;
            int8_t priority;
            bool skipEquipped;
        };

        // The compiled-in fallback page, the same layout the shipped INI uses.
        inline constexpr SlotDefault PAGE0_SLOTS[] = {
            // Eight Regular keys, matching the shipped configs/Huginn.ini since
            // 0.22.10. Emergencies keep their keys: health on 1, magicka on 2,
            // stamina on 3, and key 7 is the Other-only home for the soul-gem /
            // low-ammo / drowning prompts. The old one-job-per-key layout is
            // configs/templates/job-per-key.ini.
            { SlotClassification::Regular, true, OverrideFilter::HP,    7, true },  // 1
            { SlotClassification::Regular, true, OverrideFilter::MP,    6, true },  // 2
            { SlotClassification::Regular, true, OverrideFilter::SP,    5, true },  // 3
            { SlotClassification::Regular, true, OverrideFilter::None,  4, true },  // 4
            { SlotClassification::Regular, true, OverrideFilter::None,  3, true },  // 5
            { SlotClassification::Regular, true, OverrideFilter::None,  2, true },  // 6
            { SlotClassification::Regular, true, OverrideFilter::Other, 1, true },  // 7
            { SlotClassification::Regular, true, OverrideFilter::None,  0, true },  // 8
        };
        static_assert(std::size(PAGE0_SLOTS) == SLOTS_PER_PAGE);
    }

}  // namespace Huginn::Slot
