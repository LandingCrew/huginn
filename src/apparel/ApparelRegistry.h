#pragma once

#include "ApparelClassifier.h"
#include "ApparelData.h"

#include <array>
#include <atomic>
#include <shared_mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace Huginn::Apparel
{
   // =============================================================================
   // APPAREL REGISTRY (#65)
   // =============================================================================
   // Tracks craft-relevant wearables in the player's inventory: gear that
   // fortifies Alchemy, Smithing or Enchanting. Everything else is rejected at
   // classification and never stored.
   //
   // WHY THIS IS SMALLER THAN WeaponRegistry:
   //   - No charge tracking (apparel has no charge)
   //   - No favorites (nothing reads one — see InventoryApparel)
   //   - No "best of type" accessors (the scorer ranks on magnitude)
   //
   // EXTRALIST DEPENDENCY — the one real difference from every other registry.
   // A weapon's type and damage come from its base form, so WeaponRegistry can
   // do a useful scan immediately after load and fill in extraLists detail later.
   // Apparel cannot: fortify-crafting gear is usually PLAYER-enchanted, and a
   // player enchantment lives in ExtraEnchantment on the inventory stack, not on
   // the base form. Scanning before the stabilization window would classify every
   // player-made piece as CraftSkill::None and reject it.
   //
   // So the scan is DEFERRED rather than degraded: ReconcileApparel() is a no-op
   // until Util::IsExtraListStable(). Nothing is lost by waiting — apparel is a
   // workstation-context source, and the player is not at a forge during the
   // first 500 ms after a load. This is also why there is no m_rejected cache:
   // caching a rejection made from unreadable extraLists would make it permanent.
   //
   // THREAD SAFETY: shared_mutex, same pattern as WeaponRegistry/SpellRegistry.
   // =============================================================================

   class ApparelRegistry
   {
   public:
      ApparelRegistry() = default;
      ~ApparelRegistry() = default;

      ApparelRegistry(const ApparelRegistry&) = delete;
      ApparelRegistry& operator=(const ApparelRegistry&) = delete;
      ApparelRegistry(ApparelRegistry&&) = delete;
      ApparelRegistry& operator=(ApparelRegistry&&) = delete;

      // =============================================================================
      // LIFECYCLE
      // =============================================================================

      /**
       * @brief Drop all tracked apparel on game load
       * @note Does NOT scan — the first ReconcileApparel() after the extraList
       *       stabilization window does that. See the class comment.
       */
      void RebuildRegistry();

      /**
       * @brief Add newly acquired apparel, drop what left the inventory, refresh worn status
       * @return Number of entries added or removed (0 while extraLists are unstable)
       * @note Safe to call on the periodic reconcile tick alongside the other registries.
       */
      size_t ReconcileApparel();

      /// Ask for a reconcile on the next update tick, ahead of the 30 s timer:
      /// armour left the player's inventory (ApparelWornListener). The
      /// update loop reconciles before it scores, so a piece dropped, sold or
      /// stored is gone before the page is filled again.
      void RequestReconcile() noexcept { m_reconcileRequested.store(true, std::memory_order_relaxed); }
      [[nodiscard]] bool TakeReconcileRequest() noexcept
      {
         return m_reconcileRequested.exchange(false, std::memory_order_relaxed);
      }

      // =============================================================================
      // ACCESSORS
      // =============================================================================
      //
      // No accessor hands out a pointer into m_apparel (GetApparel went in
      // 0.24.5): a later ReconcileApparel() can reallocate the vector, so read
      // it through ForEachApparel(), which holds the shared_lock for the visit.

      /**
       * @brief Mark one entry as worn (or no longer worn) without a full scan
       * @return true if any tracked entry changed - the equipped piece, or one
       *         this equip displaced from the same body slot
       *
       * WHY THIS EXISTS: apparel has no cooldown, because isEquipped is supposed
       * to be what removes a piece from the pool once it is on the player. But
       * isEquipped is only refreshed by ReconcileApparel() on a 30 s tick, so
       * after Huginn equipped a ring the registry went on reporting it available:
       * the slot lock expired a few seconds later and the same ring was scored
       * and re-assigned for the rest of the interval. The equip path calls this
       * so the flag is true the moment the piece goes on. Equipping also clears
       * the flag on whatever this piece displaces; see the note on the sweep.
       */
      /// sweepSlot: on an equip, also clear other pieces flagged worn in the
      /// same body slot. A heuristic for callers that see only the piece going
      /// ON; ApparelWornListener passes false -- it gets the engine's own
      /// unequip event for whatever was displaced.
      bool MarkEquipped(RE::FormID formID, uint16_t uniqueID, bool equipped = true, bool sweepSlot = true);

      /**
       * @brief Iterate all tracked apparel without copying
       * @tparam Func void(const InventoryApparel&) or bool(const InventoryApparel&)
       * @note Holds the shared_lock for the whole visit; returning false stops early.
       */
      template<typename Func>
      void ForEachApparel(Func&& func) const
      {
         std::shared_lock lock(m_mutex);
         for (const auto& apparel : m_apparel) {
            if constexpr (std::is_same_v<std::invoke_result_t<Func, const InventoryApparel&>, bool>) {
               if (!func(apparel)) return;
            } else {
               func(apparel);
            }
         }
      }

      [[nodiscard]] size_t GetApparelCount() const noexcept;

      /// True while a rebuild is in flight — candidate gathering skips the registry.
      [[nodiscard]] bool IsLoading() const noexcept {
         return m_isLoading.load(std::memory_order_acquire);
      }

   private:
      /// Forms whose rejection reason has already been logged this session.
      /// The reason cannot change while the item does not, so reprinting it
      /// every 30 s reconcile is noise. Cleared with the registry.
      ///
      /// Its OWN mutex, not m_mutex. The insert happens in the classify loop,
      /// which ReconcileApparel deliberately runs outside the write lock, while
      /// RebuildRegistry clears the set holding it -- a lock only one side takes
      /// protects nothing, and a concurrent unordered_set clear and insert is
      /// heap corruption rather than the torn POD read the unsynchronised
      /// startup path is documented to tolerate.
      mutable std::mutex m_rejectionMutex;
      std::unordered_set<RE::FormID> m_reportedRejections;

      /// The counts the last "Reconciled:" line printed (scanned, enchanted
      /// rejected, craft-relevant, worn). The 30 s reconcile prints only when
      /// they change: the same line every 30 s was 128 of a 70-minute Release
      /// session's 4,568 lines for 4 distinct results (2026-12-02; 0.24.53). Cleared by
      /// RebuildRegistry so each load still prints its first result, the line
      /// that tells "scanned, found nothing" from "never ran". Under m_mutex.
      std::array<size_t, 4> m_lastReconcileSummary{};
      bool m_hasReconcileSummary = false;

      /// One inventory STACK, resolved far enough to classify.
      ///
      /// One per ExtraDataList, not one per base form. An earlier version emitted
      /// one per TESBoundObject and filled these fields last-wins across every
      /// extraList in the stack, which defeated the whole point of the uniqueID
      /// key: two player-enchanted Gold Rings collapsed into a single entry, and
      /// the surviving one could pair the first ring's enchantment with the
      /// second ring's uniqueID.
      struct ScannedApparel
      {
         RE::TESObjectARMO*    armor = nullptr;
         RE::EnchantmentItem*  enchantment = nullptr;  // player-applied if present, else base form
         bool                  isEquipped = false;
         uint16_t              uniqueID = 0;
         std::string           displayName;            // ExtraTextDisplayData, empty if not renamed
      };

      /// Walk the player's armor inventory. Requires stable extraLists; the
      /// caller checks. Runs entirely outside the write lock.
      [[nodiscard]] std::vector<ScannedApparel> ScanPlayerApparel() const;

      std::vector<InventoryApparel>          m_apparel;
      std::unordered_map<uint64_t, size_t>   m_index;   // InventoryApparel::Key() -> index

      ApparelClassifier          m_classifier;
      mutable std::shared_mutex  m_mutex;
      std::atomic<bool>          m_isLoading{false};
      std::atomic<bool>          m_reconcileRequested{false};
   };
}
