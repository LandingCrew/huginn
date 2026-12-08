#pragma once

#include "ScrollData.h"
#include "ScrollClassifier.h"
#include "core/InventoryArrival.h"    // CapacityLatch (0.24.62)
#include "registry/FormRegistry.h"       // Huginn::Registry::FormRegistry core (finding #8)
#include "util/InventoryUtil.h"          // Util::InventoryItemMap (shared inventory scan)

namespace Huginn::Scroll
{
   // =============================================================================
   // SCROLL CHANGE EVENT (v0.7.7)
   // =============================================================================
   // Emitted when scroll counts change. A consumed scroll (delta < 0) breaks
   // its slot lock and confirms the consumption through
   // SelectionTracker::OnConsumed, which feeds both learners; an acquired one
   // (delta > 0) is an inventory update.
   // =============================================================================

   struct ScrollChangeEvent
   {
      RE::FormID formID;
      std::string name;
      int32_t delta;  // Positive = acquired, Negative = consumed

      [[nodiscard]] bool IsConsumption() const noexcept { return delta < 0; }
      [[nodiscard]] bool IsAcquisition() const noexcept { return delta > 0; }
   };

   // =============================================================================
   // SCROLL REGISTRY (v0.7.7)
   // =============================================================================
   // Tracks scrolls in player inventory.
   //
   // ARCHITECTURE:
   // - Storage/indexing/locking and the generic query helpers come from the
   //   shared Registry::FormRegistry core (finding #8). ScrollRegistry adds only
   //   the scroll-specific scan, classify, two-tier refresh, and typed accessors.
   // - Delta scan (500ms): Fast count comparison, emits change events
   // - Full reconcile (30s): Adds new scrolls, removes gone scrolls
   //
   // DESIGN NOTES:
   // - Separate from ItemRegistry since scrolls are RE::ScrollItem, not RE::AlchemyItem
   // - Uses ScrollClassifier which delegates to SpellClassifier for effect analysis
   // =============================================================================

   class ScrollRegistry : public Registry::FormRegistry<ScrollRegistry, InventoryScroll>
   {
   public:
      // Constructor takes SpellClassifier dependency (for ScrollClassifier)
      explicit ScrollRegistry(const Spell::SpellClassifier& spellClassifier);
      ~ScrollRegistry() = default;

      // CRTP contract for FormRegistry: where the FormID lives on an entry.
      [[nodiscard]] static RE::FormID FormIDOf(const InventoryScroll& scroll) noexcept
      {
         return scroll.data.formID;
      }

      // =============================================================================
      // LIFECYCLE
      // =============================================================================

      /**
       * @brief Full inventory scan and rebuild on game load
       * @note Clears existing registry and reclassifies all scrolls
       */
      void RebuildRegistry();

      // =============================================================================
      // TWO-TIER REFRESH STRATEGY
      // =============================================================================

      /**
       * @brief Fast delta scan (call at 500ms intervals)
       * @return Vector of change events (consumed/acquired scrolls)
       */
      std::vector<ScrollChangeEvent> RefreshCounts();

      /** @brief Fast delta scan with pre-fetched player pointer (v0.7.19 S2 optimization) */
      std::vector<ScrollChangeEvent> RefreshCounts(RE::PlayerCharacter* player);

      /**
       * @brief Delta scan reusing an already-scanned inventory (v0.18 G optimization)
       * @param registerNew An arrival is pending (0.24.62,
       *        core/InventoryArrival.h): the scan also adds the scrolls it
       *        finds untracked, each reported as an acquisition (delta = its
       *        count) so the caller marks the page dirty. Adds only: removals
       *        stay with the 30 s reconcile.
       * @note Lets the update loop run ONE GetInventorySafe pass for items + scrolls
       */
      std::vector<ScrollChangeEvent> RefreshCounts(
         RE::PlayerCharacter* player, const Util::InventoryItemMap& inventory, bool registerNew);

      /// 0.24.62: a scroll ARRIVED in the player's inventory
      /// (WeaponDepartureListener, the container-change sink). The next delta
      /// scan registers what it finds untracked
      /// (core::InventoryArrival::PlanDeltaScan). One flag; taken by the scan
      /// before it runs; cleared at kPreLoadGame.
      void RequestArrivalScan() noexcept { m_arrivalRequested.store(true, std::memory_order_relaxed); }
      [[nodiscard]] bool ArrivalRequested() const noexcept { return m_arrivalRequested.load(std::memory_order_relaxed); }
      [[nodiscard]] bool TakeArrivalRequest() noexcept
      {
         return m_arrivalRequested.exchange(false, std::memory_order_relaxed);
      }
      void ClearArrivalRequest() noexcept { m_arrivalRequested.store(false, std::memory_order_relaxed); }

      /**
       * @brief Full scroll reconciliation (call at 30s intervals)
       * @return Number of scrolls added or removed
       */
      size_t ReconcileScrolls();

      /** @brief Full reconciliation with pre-fetched player pointer (v0.7.19 S2 optimization) */
      size_t ReconcileScrolls(RE::PlayerCharacter* player);

      // =============================================================================
      // ACCESSORS
      // =============================================================================

      // Thin forwarders keeping the historical public names (zero call-site churn).
      [[nodiscard]] size_t GetScrollCount() const noexcept { return EntryCount(); }

      /** @brief Zero-allocation visitor over all scrolls (holds shared_lock). */
      template<typename Func>
      void ForEachScroll(Func&& func) const { ForEachEntry(std::forward<Func>(func)); }

      // =============================================================================
      // DEBUG
      // =============================================================================

      /** @brief Log all tracked scrolls to debug log */
      void LogAllScrolls() const;

   private:
      // =============================================================================
      // INTERNAL HELPERS
      // =============================================================================

      // Scan player inventory for scrolls (single GetInventory traversal).
      [[nodiscard]] std::vector<std::pair<RE::ScrollItem*, int32_t>> ScanPlayerInventory() const;
      [[nodiscard]] std::vector<std::pair<RE::ScrollItem*, int32_t>> ScanPlayerInventory(RE::PlayerCharacter* player) const;
      // Build the scroll list from an already-scanned inventory map (v0.18 G).
      // Non-scroll entries in the map are ignored.
      [[nodiscard]] std::vector<std::pair<RE::ScrollItem*, int32_t>> ScanPlayerInventory(const Util::InventoryItemMap& inventory) const;

      // Shared delta-diff tail for the RefreshCounts overloads.
      std::vector<ScrollChangeEvent> RefreshCountsFromScan(
         const std::vector<std::pair<RE::ScrollItem*, int32_t>>& currentInventory, bool registerNew = false);

      // Add scroll to registry. Assumes m_mutex held by caller.
      void AddScroll(RE::ScrollItem* scroll, int32_t count);

      // Remove scroll by FormID (swap-pop). Assumes m_mutex held by caller.
      bool RemoveScroll(RE::FormID formID);

      // Scroll classifier instance (storage/index/mutex/isLoading live in the base).
      ScrollClassifier m_classifier;

      // Set from the game's event thread (RequestArrivalScan), taken on the update thread
      std::atomic<bool> m_arrivalRequested{ false };
      // The capacity warning, once per time the registry fills (under m_mutex)
      Core::InventoryArrival::CapacityLatch m_capacityWarn;
   };
}
