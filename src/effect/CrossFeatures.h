#pragma once

// =============================================================================
// RUNTIME CROSS-FEATURES -- the cap(i) columns that need the live state
// =============================================================================
// overshoot_health/_magicka/_stamina, weapon_charge, stack_count,
// ammo_matches_launcher, school_fortified, skill_matches_hand (0.24.60)
// (effects.csv). The math is in core/CrossFeatures.h (host-tested); this file
// only gathers its inputs from the StateManager's player snapshot, the
// inventory stack and (skill_matches_hand) the need vector's loadout needs.
//
// Since R8.3 (0.24.0) they are attributes of the choice score: the pipeline
// (PipelineCoordinator::AttrOf -> Core::Choice::MakeAttr) and the selection
// log v3 call ComputeRuntimeFeatures for the candidates they hold; `hg cap`
// and `hg theta <FormID>` show them.
// =============================================================================

#include "core/NeedEvaluator.h"
#include "effect/EffectCatalog.h"
#include "state/PlayerActorState.h"

namespace Huginn::Effect
{
    struct RuntimeFeatures
    {
        float overshootHealth = 0.0f;
        float overshootMagicka = 0.0f;
        float overshootStamina = 0.0f;
        float weaponCharge = 0.0f;
        float stackCount = 0.0f;
        float ammoMatchesLauncher = 0.0f;
        float schoolFortified = 0.0f;
        float skillMatchesHand = 0.0f;   // 0.24.60
    };

    struct StackInfo
    {
        std::int32_t count = 0;
        float charge = 0.0f;     // current enchantment charge (ExtraCharge), if any
        float maxCharge = 0.0f;  // the enchantment's capacity
    };

    /// The runtime columns of one item for the player's state right now.
    /// `needs`: the need vector's values (NeedMonitor) the row is scored or
    /// logged with; skill_matches_hand reads its loadout needs, as the offline
    /// fit reads the logged ones (core/CrossFeatures.h SkillMatchesHand).
    [[nodiscard]] RuntimeFeatures ComputeRuntimeFeatures(const CatalogEntry& item, const State::PlayerActorState& player,
                                                         const StackInfo& stack, const Core::Needs::NeedArray& needs);

    /// Does `actor` have the perk with this FormID? (A read of its perk list;
    /// false for a FormID that is not a perk.)
    /// MAIN THREAD ONLY, for the reason PerkAdjustedCap below gives: it calls
    /// Actor::HasPerk, which walks the game's perk array, and from the update
    /// loop that races the main thread adding a perk. Today only `hg cap`
    /// calls it (directly and through PerkAdjustedCap), on the main thread. Off the main
    /// thread, test a copy of the perk FormIDs taken with the StateManager
    /// snapshot instead.
    [[nodiscard]] bool HasPerkId(const RE::Actor* actor, RE::FormID perk);

    /// cap(i) with the item's perk rows the actor meets (0.23.30;
    /// Core::Effect::WithPerks): the catalog's cap is the same for every
    /// character, and a perk-gated row (Impact's stagger, Deep Freeze,
    /// Respite, the "(Improved)" rows) counts only for one who has the perk.
    /// MAIN THREAD ONLY: it calls Actor::HasPerk, which walks the game's perk
    /// array; from the update loop that is a data race with the main thread
    /// adding a perk (level-up menu, a script), not merely a stale read. Today
    /// only `hg cap` calls it, on the main thread. R8 must not call it from
    /// the update loop: copy the player's perk FormIDs out with the
    /// StateManager snapshot on the main thread and call
    /// Core::Effect::WithPerks on that copy (CLAUDE.md, thread safety).
    [[nodiscard]] Core::Effect::Cap PerkAdjustedCap(const CatalogEntry& item, const RE::Actor* actor);
}
