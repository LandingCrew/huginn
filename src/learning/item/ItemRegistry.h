#pragma once

#include "ItemData.h"
#include "ItemClassifier.h"
#include "core/InventoryArrival.h"    // CapacityLatch (0.24.62)
#include "registry/FormRegistry.h"       // Huginn::Registry::FormRegistry core (finding #8)
#include "util/InventoryUtil.h"          // Util::InventoryItemMap (shared inventory scan)

namespace Huginn::Item
{
   // =============================================================================
   // SCANNED ITEM STRUCTS (v0.7.19)
   // =============================================================================
   // Store FormID alongside form pointer to avoid redundant GetFormID() calls
   // when building lookup maps. FormID is captured once during initial scan.
   // =============================================================================

   struct ScannedAlchemyItem
   {
      RE::AlchemyItem* item;
      RE::FormID formID;  // OPTIMIZATION (S5): Captured once during scan
      int32_t count;
   };

   struct ScannedSoulGem
   {
      RE::TESSoulGem* soulGem;
      RE::FormID formID;  // OPTIMIZATION (S5): Captured once during scan
      int32_t count;
      int32_t filledCount = 0;  // v0.10.0: Count of gems with souls (for weapon recharge)
      // Best soul actually held by any instance of this form, as RE::SOUL_LEVEL
      // (0 = none). This, not the gem's capacity, is how much charge it returns —
      // a Grand gem holding a petty soul recharges like a petty gem while costing
      // you the Grand. The scan is the only place both fill paths are visible.
      int32_t bestSoulLevel = 0;
   };

   // =============================================================================
   // INVENTORY SCAN RESULT (v0.7.19)
   // =============================================================================
   // Combined result from single inventory traversal, avoiding duplicate iterations
   // for alchemy items and soul gems. Used by RefreshCounts, ReconcileItems, and
   // RebuildRegistry to halve SKSE API calls on hot paths.
   // =============================================================================

   // A carried light source in the player's inventory. Torches ride the
   // item scan rather than a registry of their own: there is no
   // classification to cache, only a form, a name and a count.
   struct TrackedTorch
   {
      RE::FormID formID = 0;
      std::string_view name;  // the form's own FULL name: persistent
      int32_t count = 0;

      bool operator==(const TrackedTorch&) const = default;
   };

   struct InventoryScanResult
   {
      std::vector<ScannedAlchemyItem> alchemyItems;
      std::vector<ScannedSoulGem> soulGems;
      std::vector<TrackedTorch> torches;
   };

   // =============================================================================
   // INVENTORY ITEM (v0.7.4)
   // =============================================================================
   // Wraps ItemData with inventory count tracking for delta detection.
   // Unlike spells which are either known or not, items have quantities that
   // change frequently through consumption and looting.
   // =============================================================================

   struct InventoryItem
   {
      ItemData data;              // Classification data
      int32_t count = 0;          // Current inventory count
      int32_t previousCount = 0;  // Count at last full reconciliation (for delta detection)

      // String representation for logging
      [[nodiscard]] std::string ToString() const
      {
      return std::format(
        "InventoryItem[{}, count={}, prev={}]",
        data.name,
        count,
        previousCount);
      }
   };

   // =============================================================================
   // ITEM CHANGE EVENT (v0.7.4)
   // =============================================================================
   // Emitted when item counts change. A consumed item (delta < 0) breaks its
   // slot lock and confirms the consumption through SelectionTracker::OnConsumed,
   // which feeds both learners; an acquired one (delta > 0) is an inventory
   // update.
   // =============================================================================

   struct ItemChangeEvent
   {
      RE::FormID formID;
      std::string name;
      ItemType type;
      int32_t delta;  // Positive = acquired, Negative = consumed

      [[nodiscard]] bool IsConsumption() const noexcept { return delta < 0; }
      [[nodiscard]] bool IsAcquisition() const noexcept { return delta > 0; }
   };

   // =============================================================================
   // ITEM REGISTRY (v0.7.4)
   // =============================================================================
   // Tracks alchemy items (potions, poisons, food) and soul gems in player inventory.
   //
   // KEY DIFFERENCE FROM SPELLREGISTRY:
   // Items have quantities that change frequently (consumption/looting), requiring
   // a two-tier refresh strategy:
   //   - Delta scan (500ms): Fast count comparison, emits change events
   //   - Full reconcile (30s): Adds new items, removes gone items
   //
   // THREAD SAFETY:
   // - Read-write locking via shared_mutex (same pattern as SpellRegistry)
   //
   // =============================================================================

   class ItemRegistry : public Registry::FormRegistry<ItemRegistry, InventoryItem>
   {
   public:
      ItemRegistry();
      ~ItemRegistry() = default;

      // CRTP contract for FormRegistry: where the FormID lives on an entry.
      [[nodiscard]] static RE::FormID FormIDOf(const InventoryItem& item) noexcept
      {
         return item.data.formID;
      }

      // =============================================================================
      // LIFECYCLE
      // =============================================================================


      /**
       * @brief Full inventory scan and rebuild on game load
       * @note Clears existing registry and reclassifies all items
       */
      void RebuildRegistry();

      // =============================================================================
      // TWO-TIER REFRESH STRATEGY
      // =============================================================================

      /**
       * @brief Fast delta scan (call at 500ms intervals)
       * @return Vector of change events (consumed/acquired items)
       * @note O(n) where n = inventory size, no reclassification
       * @note Only detects count changes for tracked items
       */
      std::vector<ItemChangeEvent> RefreshCounts();

      /**
       * @brief Fast delta scan with pre-fetched player pointer (v0.7.19 S2 optimization)
       * @param player Pre-fetched player pointer (avoids redundant GetSingleton)
       */
      std::vector<ItemChangeEvent> RefreshCounts(RE::PlayerCharacter* player);

      /**
       * @brief Delta scan reusing an already-scanned inventory (v0.18 G optimization)
       * @param player    Pre-fetched player pointer (null-check only)
       * @param inventory Shared inventory map (may contain non-alchemy/soulgem
       *                  entries, e.g. scrolls — they are ignored by type check)
       * @param registerNew An arrival is pending (0.24.62,
       *        core/InventoryArrival.h): the scan also adds the forms it finds
       *        untracked, each reported as an acquisition (delta = its count)
       *        so the caller marks the page dirty. Adds only: removals stay
       *        with the 30 s reconcile.
       * @note Lets the update loop run ONE GetInventorySafe pass for items + scrolls
       */
      std::vector<ItemChangeEvent> RefreshCounts(
         RE::PlayerCharacter* player, const Util::InventoryItemMap& inventory, bool registerNew);

      /// 0.24.62: an alchemy item or soul gem ARRIVED in the player's
      /// inventory (WeaponDepartureListener, the container-change sink). The
      /// next delta scan registers what it finds untracked
      /// (core::InventoryArrival::PlanDeltaScan): a new potion is a candidate
      /// within 500 ms instead of up to 30 s later. One flag; taken by the
      /// scan before it runs; cleared at kPreLoadGame.
      void RequestArrivalScan() noexcept { m_arrivalRequested.store(true, std::memory_order_relaxed); }
      [[nodiscard]] bool ArrivalRequested() const noexcept { return m_arrivalRequested.load(std::memory_order_relaxed); }
      [[nodiscard]] bool TakeArrivalRequest() noexcept
      {
         return m_arrivalRequested.exchange(false, std::memory_order_relaxed);
      }
      void ClearArrivalRequest() noexcept { m_arrivalRequested.store(false, std::memory_order_relaxed); }

      /**
       * @brief Full item reconciliation (call at 30s intervals)
       * @return Number of items added or removed
       * @note Adds new items, removes gone items, updates previousCount snapshot
       * @note O(n) + O(m) classifications where m = new items
       */
      size_t ReconcileItems();

      /**
       * @brief Full reconciliation with pre-fetched player pointer (v0.7.19 S2 optimization)
       * @param player Pre-fetched player pointer (avoids redundant GetSingleton)
       */
      size_t ReconcileItems(RE::PlayerCharacter* player);

      // =============================================================================
      // ACCESSORS
      // =============================================================================

      /**
       * @brief Get item by FormID
       * @param formID The item's form ID
       * @return Pointer to InventoryItem, or nullptr if not found
       */
      [[nodiscard]] const InventoryItem* GetItem(RE::FormID formID) const;

      // 0.24.57: the potion views by the old classifier's type and tags (the
      // restore, resist, cure, fortify, invisibility and waterbreathing lists,
      // the best-of-type picks, the list by type) fed only the debug window and
      // the in-game tests, and retired with the old engine.

      // =============================================================================
      // SOUL GEM ACCESSORS (SoulGemScanner v0.7.8)
      // =============================================================================

      /**
       * @brief Get all soul gems sorted by soul held (highest first)
       * @param topK Maximum number of results (default 3, 0 = all)
       * @return Vector of pointers to soul gems, sorted by magnitude descending
       * @note OPTIMIZATION (v0.7.20 H4): Uses partial_sort for O(n log k) vs O(n log n)
       */
      [[nodiscard]] std::vector<const InventoryItem*> GetSoulGems(size_t topK = 3) const;

      /**
       * @brief Get best soul gem for recharge (largest soul HELD, filled only)
       * @return Pointer to the gem holding the largest soul, or nullptr if none
       */
      [[nodiscard]] const InventoryItem* GetBestSoulGem() const noexcept;

      // R11: the potion picks by the old classifier's type and tags are gone
      // (the restore pick, the cure, waterbreathing); OverrideManager picks
      // by the effect catalog's facets (BestRestorePotion and its finders).

      // Thin forwarders keeping the historical public names (zero call-site churn).
      // Count / copy-out / loading-flag / iteration all live in the shared core.
      [[nodiscard]] size_t GetItemCount() const noexcept { return EntryCount(); }
      [[nodiscard]] std::vector<InventoryItem> GetAllItems() const { return AllEntriesCopy(); }

      /** @brief Zero-allocation visitor over all items (holds shared_lock). */
      template<typename Func>
      void ForEachItem(Func&& func) const { ForEachEntry(std::forward<Func>(func)); }

      // =============================================================================
      // DEBUG
      // =============================================================================

      /**
       * @brief Log all tracked items to debug log
       */
      void LogAllItems() const;

   private:
      // =============================================================================
      // INTERNAL HELPERS
      // =============================================================================

      /**
       * @brief Combined inventory scan for all item types (v0.7.19)
       * @return InventoryScanResult with both alchemy items and soul gems
       * @note Single traversal via GetInventoryChanges()->entryList
       */
      [[nodiscard]] InventoryScanResult ScanPlayerInventoryAll() const;

      /**
       * @brief Combined scan with pre-fetched player pointer (v0.7.19 S2 optimization)
       * @param player Pre-fetched player pointer (avoids redundant GetSingleton)
       */
      [[nodiscard]] InventoryScanResult ScanPlayerInventoryAll(RE::PlayerCharacter* player) const;

      /**
       * @brief Build a scan result from an already-scanned inventory map (v0.18 G).
       * @note The map may hold entries of other form types (e.g. scrolls); only
       *       alchemy items and soul gems are picked out.
       */
      [[nodiscard]] InventoryScanResult ScanPlayerInventoryAll(const Util::InventoryItemMap& inventory) const;

      /**
       * @brief Shared delta-diff tail for both RefreshCounts overloads.
       */
      std::vector<ItemChangeEvent> RefreshCountsFromScan(const InventoryScanResult& scanResult,
                                                         bool registerNew = false);

      /**
       * @brief Add the scanned forms the registry does not hold (the
       *        reconcile's adds; the delta scan's on an arrival). Assumes
       *        m_mutex held. Appends an acquisition event per add if `added`.
       * @return Number of forms added
       */
      size_t AddUntrackedLocked(const InventoryScanResult& scanResult, std::vector<ItemChangeEvent>* added);

      /**
       * @brief Add item to registry
       * @param item The alchemy item to add
       * @param count Current inventory count
       */
      void AddItem(RE::AlchemyItem* item, int32_t count);

      /**
       * @brief Add soul gem to registry (v0.7.8)
       * @param soulGem The soul gem to add
       * @param count Current inventory count
       * @note Soul gems are TESSoulGem, not AlchemyItem - handled separately
       */
      void AddSoulGem(RE::TESSoulGem* soulGem, int32_t count, int32_t filledCount,
                      int32_t bestSoulLevel);

      /**
       * @brief Remove item from registry by FormID
       * @param formID The form ID to remove
       * @return true if removed, false if not found
       * @note Uses swap-remove pattern for O(1) deletion
       */
      bool RemoveItem(RE::FormID formID);

      // =============================================================================
      // STORAGE
      // =============================================================================
      // Dual-index storage, mutex, and loading flag live in the FormRegistry base.

      // Scratch maps for RefreshCounts delta scans (2 Hz). Populated OUTSIDE
      // m_mutex; safe only because RefreshCounts has a single caller on the
      // poll thread. Do not touch from any other path.
      std::unordered_map<RE::FormID, int32_t> m_scanCounts;
      std::unordered_map<RE::FormID, int32_t> m_scanFilledCounts;
      // Parallel to m_scanFilledCounts: the delta scan refreshes fill state every
      // 500ms, so the soul level behind it has to travel the same path or a gem
      // filled by Soul Trap would rank on a stale value until the 30s reconcile.
      std::unordered_map<RE::FormID, int32_t> m_scanSoulLevels;

      // Set from the game's event thread (RequestArrivalScan), taken on the update thread
      std::atomic<bool> m_arrivalRequested{ false };
      // The capacity warning, once per time the registry fills (under m_mutex)
      Core::InventoryArrival::CapacityLatch m_capacityWarn;

      // Torches from the last scan (under m_mutex), and whether that list
      // changed since the update loop last asked (so a torch picked up in a
      // dark cave reaches the bar without waiting for a state change).
      std::vector<TrackedTorch> m_torches;
      std::atomic<bool> m_torchesChanged{ false };
      // Torches whose count fell since the update loop last asked (dropped,
      // burned out). Under m_mutex.
      std::vector<RE::FormID> m_torchDecreases;
      void SetTorchesLocked(const std::vector<TrackedTorch>& torches);

   public:
      /// Copy of the carried torches from the last inventory scan.
      [[nodiscard]] std::vector<TrackedTorch> GetTorches() const;
      /// True once after the torch list changes (count or kind).
      [[nodiscard]] bool ConsumeTorchesChanged() noexcept { return m_torchesChanged.exchange(false); }
      /// Torches whose count fell since the last call, so their slot locks can
      /// be broken the way ProcessInventoryChanges breaks an item's.
      [[nodiscard]] std::vector<RE::FormID> ConsumeTorchDecreases();
      /// How many of this torch the last scan found (0 if none).
      [[nodiscard]] int32_t GetTorchCount(RE::FormID formID) const;
   private:

      // Item classifier instance
      ItemClassifier m_classifier;
   };
}
