#pragma once

#include "ApparelData.h"

namespace Huginn::Apparel
{
   // =============================================================================
   // APPAREL CLASSIFIER (#65)
   // =============================================================================
   // Decides whether a wearable is craft-relevant or skill gear (0.24.64,
   // core/SkillGear.h), and if so which skills it fortifies and by how much.
   //
   // CLASSIFICATION IS THE SCOPE GUARD. Anything that fortifies neither a craft
   // nor a skill the player can hold is rejected by the registry, so the
   // candidate pool never grows by the size of the wardrobe. A held skill is
   // read off the effect catalog's column for the effect (so effect overrides
   // count); before the catalog is ready no piece is skill gear, and the
   // registry classifies again once it is.
   // Widening the feature to resist/carry-weight gear starts at
   // Apparel::CraftSkillForActorValue (ApparelData.h) — but it is NOT "and
   // nothing else" any more. ItemClassifier::DetermineFortifySkillType shares
   // that function, so an actor value added there changes how POTIONS are
   // tagged and classified as well. That is the point of sharing it, and it is
   // the thing to check before widening.
   //
   // BOTH ENCHANTMENT SOURCES MATTER: base-form enchantments (TESEnchantableForm::
   // formEnchanting, e.g. vanilla's pre-enchanted circlets) and player-applied
   // ones (ExtraEnchantment on the inventory stack). Fortify-crafting gear is
   // usually player-made, so handling only formEnchanting would miss the common
   // case. The caller resolves which enchantment applies and passes it in.
   // =============================================================================

   class ApparelClassifier
   {
   public:
      ApparelClassifier() = default;
      ~ApparelClassifier() = default;

      /**
       * @brief Classify a wearable by its effective enchantment
       * @param armor The armor form
       * @param enchantment Effective enchantment (player-applied if present, else
       *                    the base form's). May be null for unenchanted gear.
       * @return ApparelData; neither craft-relevant nor skill gear means "not a candidate"
       */
      [[nodiscard]] ApparelData ClassifyApparel(
         RE::TESObjectARMO* armor,
         RE::EnchantmentItem* enchantment) const;

      /**
       * @brief Map an ActorValue to the crafting skill it fortifies
       * @return CraftSkill::None for any AV that is not craft-relevant
       * @note Mirrors the AV vocabulary in ItemClassifier::DetermineFortifySkillType,
       *       including the LoreRim *PowerModifier variants.
       */
      [[nodiscard]] static CraftSkill CraftSkillForActorValue(RE::ActorValue av) noexcept;
      // NOTE: this is NOT shared with ItemClassifier::DetermineFortifySkillType,
      // despite what an earlier version of this comment claimed. The two have
      // already drifted: ItemClassifier has no case for the Modifier series, so a
      // potion carrying kAlchemyModifier falls into its default and is never
      // tagged. Unifying them is open work, not a description of today.

   private:
      /// Biped slot from the armor's slot mask (display/logging only).
      [[nodiscard]] static ApparelSlot DetermineSlot(RE::TESObjectARMO* armor) noexcept;
   };
}
