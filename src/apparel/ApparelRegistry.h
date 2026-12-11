#pragma once

#include "ApparelClassifier.h"
#include "ApparelData.h"
#include "core/GearPutBack.h"

#include <array>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Huginn::Apparel
{
   /// Why a press on a put-back is withdrawn from the selections.
   inline constexpr std::string_view kPutBackUndo = "gear put back";

   // =============================================================================
   // APPAREL REGISTRY (#65)
   // =============================================================================
   // Tracks the wearables in the player's inventory worth offering: gear that
   // fortifies Alchemy, Smithing or Enchanting (craft gear), gear that fortifies
   // a skill the player can hold (skill gear, 0.24.64, core/SkillGear.h), and
   // whatever armour skill gear took off (core/GearPutBack.h). Everything else
   // is rejected and never stored.
   //
   // WHY THIS IS SMALLER THAN WeaponRegistry:
   //   - No charge tracking (apparel has no charge)
   //   - No favorites (nothing reads one — see InventoryApparel)
   //   - No "best of type" accessors (the scorer ranks on magnitude)
   //
   // EXTRALIST DEPENDENCY — the one real difference from every other registry.
   // A weapon's type and damage come from its base form, so WeaponRegistry can
   // do a useful scan immediately after load and fill in extraLists detail later.
   // Apparel cannot: fortify gear is usually PLAYER-enchanted, and a
   // player enchantment lives in ExtraEnchantment on the inventory stack, not on
   // the base form. Scanning before the stabilization window would classify every
   // player-made piece as CraftSkill::None and reject it.
   //
   // So the scan is DEFERRED rather than degraded: ReconcileApparel() is a no-op
   // until Util::IsExtraListStable(). Nothing is lost by waiting the first
   // 500 ms after a load. This is also why there is no m_rejected cache:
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
      /// Also true once the effect catalog is ready after a reconcile that ran
      /// without it (no piece was skill gear then).
      [[nodiscard]] bool TakeReconcileRequest() noexcept;

      /// Armour reached the player (0.24.64): reconcile within
      /// core::InventoryArrival::kArrivalSpacingMs, not at the 30 s timer.
      void RequestArrivalReconcile() noexcept { m_arrivalRequested.store(true, std::memory_order_relaxed); }
      [[nodiscard]] bool ArrivalRequested() const noexcept { return m_arrivalRequested.load(std::memory_order_relaxed); }
      void TakeArrivalRequest() noexcept { m_arrivalRequested.store(false, std::memory_order_relaxed); }

      /// kPreLoadGame: no request survives a load (core/InventoryArrival.h).
      void ClearRequests() noexcept
      {
         m_reconcileRequested.store(false, std::memory_order_relaxed);
         m_arrivalRequested.store(false, std::memory_order_relaxed);
      }

      // =============================================================================
      // SKILL GEAR (0.24.64): the skills held (core/SkillGear.h) and the armour
      // skill gear took off (core/GearPutBack.h)
      // =============================================================================

      /// A player armour equip or unequip, any route (ApparelWornListener). Any thread.
      void OnArmourEvent(const RE::TESObjectARMO& armor, uint16_t uniqueID, bool equipped);

      /// Every tick, with the skills in hand now: what is held
      /// (Core::SkillGear::HeldSkills) and what is due to go back on. A due
      /// change asks for a reconcile. True when the page may change: the caller
      /// asks for a pipeline run. Logs what was remembered and what ended.
      [[nodiscard]] bool TickSkillGear(Core::SkillGear::Mask skillsInHand);

      /// The skills that count as in hand (Core::Gate::Inputs::skillsInHand).
      [[nodiscard]] Core::SkillGear::Mask HeldSkills() const noexcept
      {
         return m_heldMask.load(std::memory_order_relaxed);
      }

      /// The piece to offer back now?
      [[nodiscard]] bool IsPutBackDue(RE::FormID formID, uint16_t uniqueID) const;

      /// Is this what skill gear took off, due or not?
      [[nodiscard]] bool IsPutBack(RE::FormID formID, uint16_t uniqueID) const;

      /// Is a Huginn press on this piece its put-back -- an undo, which
      /// teaches nothing? Asked as the key or wheel entry is used.
      [[nodiscard]] bool IsPutBackPress(RE::FormID formID, uint16_t uniqueID) const;

      /// Forget it all (a load, `hg reset all`).
      void ResetPutBack();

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

      /// The counts the last "Reconciled:" line printed (craft and skill gear,
      /// worn among it). The reconcile prints only when they change: the
      /// same line every 30 s was 128 of a 70-minute Release
      /// session's 4,568 lines for 4 distinct results (2026-12-02; 0.24.53). Cleared by
      /// RebuildRegistry so each load still prints its first result, the line
      /// that tells "scanned, found nothing" from "never ran". Under m_mutex.
      std::array<size_t, 2> m_lastReconcileSummary{};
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
         bool                  playerEnchanted = false;
         bool                  isEquipped = false;
         uint16_t              uniqueID = 0;
         std::string           displayName;            // ExtraTextDisplayData, empty if not renamed
      };

      /// Walk the player's armor inventory. Requires stable extraLists; the
      /// caller checks. Runs entirely outside the write lock.
      [[nodiscard]] std::vector<ScannedApparel> ScanPlayerApparel() const;

      /// The entry an equip event means, in m_apparel, or its size for none;
      /// under m_mutex. The event's stack; else the form's uniqueID-0 entry (a
      /// piece gains its uniqueID when it is first worn); else, for an event
      /// without one, the form's only entry -- not a player-enchanted one,
      /// which shares its formID with plain copies not held here.
      [[nodiscard]] size_t FindForEvent(RE::FormID formID, uint16_t uniqueID) const;

      /// Its own lock: never take m_mutex while holding it.
      mutable std::mutex          m_putBackMutex;
      Core::SkillGear::PutBack    m_putBack;
      Core::SkillGear::HeldSkills m_held;
      std::atomic<Core::SkillGear::Mask> m_heldMask{0};   // m_held's, for the pipeline

      std::vector<InventoryApparel>          m_apparel;
      std::unordered_map<uint64_t, size_t>   m_index;   // InventoryApparel::Key() -> index

      ApparelClassifier          m_classifier;
      mutable std::shared_mutex  m_mutex;
      std::atomic<bool>          m_isLoading{false};
      std::atomic<bool>          m_reconcileRequested{false};
      std::atomic<bool>          m_arrivalRequested{false};
      std::atomic<bool>          m_classifiedWithoutCatalog{false};
   };
}
