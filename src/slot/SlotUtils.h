#pragma once

#include "SlotAssignment.h"
#include "SlotLocker.h"
#include "SlotClassifier.h"
#include "ui/SlotTypes.h"
#include "weapon/WeaponData.h"
#include <set>
#include <spdlog/spdlog.h>

namespace Huginn::Slot
{
    // =============================================================================
    // SLOT UTILITIES
    // =============================================================================
    // Helper functions for converting SlotAssignments to widget/wheeler formats.
    // =============================================================================

    /// Get a short display name for a slot classification (for "No X" messages).
    /// Returns a string_view into static storage — no allocation per empty slot.
    [[nodiscard]] inline constexpr std::string_view GetClassificationDisplayName(SlotClassification c) noexcept
    {
        // Tripwire: adding a SlotClassification means this switch (and the other
        // classification switches in SlotConfig.h/SlotClassifier.cpp/SlotSettings.cpp)
        // may need a new case — they default to a generic fallback otherwise.
        static_assert(SLOT_CLASSIFICATION_COUNT == 24,
            "SlotClassification changed — review GetClassificationDisplayName and sibling switches");
        switch (c) {
            case SlotClassification::DamageAny:   return "damage";
            case SlotClassification::DamageMagic: return "attack magic";
            case SlotClassification::PoisonsAny:  return "poisons";
            case SlotClassification::HealingAny:  return "healing";
            case SlotClassification::BuffsAny:    return "buffs";
            case SlotClassification::DefensiveAny: return "defensive";
            case SlotClassification::SummonsAny:  return "summons";
            case SlotClassification::Utility:     return "utility";
            case SlotClassification::PotionsAny:  return "potions";
            case SlotClassification::ScrollsAny:  return "scrolls";
            case SlotClassification::SpellsAny:   return "spells";
            case SlotClassification::SpellsDestruction: return "destruction spells";
            case SlotClassification::SpellsRestoration: return "restoration spells";
            case SlotClassification::SpellsConjuration: return "conjuration spells";
            case SlotClassification::SpellsIllusion:    return "illusion spells";
            case SlotClassification::SpellsAlteration:  return "alteration spells";
            case SlotClassification::WeaponsAny:  return "weapons";
            case SlotClassification::ApparelAny:  return "gear";
            default:                              return "match";
        }
    }

    /// Convert a SlotAssignment to SlotContent for display layers.
    /// Handles all candidate types and assignment types appropriately.
    [[nodiscard]] inline UI::SlotContent ToSlotContentBody(const SlotAssignment& assignment)
    {
        if (assignment.IsEmpty() || !assignment.HasCandidate()) {
            // Show "(No healing)" etc. for typed slots, "(Learning...)" for Regular
            if (assignment.classification != SlotClassification::Regular) {
                std::string msg = std::format("(No {})", GetClassificationDisplayName(assignment.classification));
                return UI::SlotContent::NoMatch(msg);
            }
            return UI::SlotContent::NoMatch("(Learning...)");
        }

        const auto& candidate = *assignment.candidate;
        const std::string& name = assignment.name;
        // The widget's "confidence" payload: AS2 takes it and never reads it
        // (IntuitionBackend.h). R8.4: 0. It was exp(score), the utility under
        // the R7 bridge, which no longer means anything on the choice score.
        constexpr float confidence = 0.0f;
        const RE::FormID formID = assignment.formID;

        // Handle by assignment type first
        if (assignment.IsOverride()) {
            // Override potions get specific styling for health/magicka/stamina
            // R11: the restore it carries, from the effect catalog (core/CapFacets.h).
            if (candidate.Is<Candidate::ItemCandidate>()) {
                const auto f = SlotClassifier::SubjectOf(candidate).facets;
                using F = Core::Facets::F;
                // The vital the override surfaced it for first: a mixed Restore
                // Health + Magicka potion the LowMagicka override picked (its
                // ranking reads the potion's own magicka row) is a magicka potion
                // here. Otherwise the first restore it carries.
                switch (Candidate::GetBase(candidate.candidate).overrideReason) {
                    case Context::ContextReason::CriticalHealth:
                    case Context::ContextReason::LowHealth:
                        if (f.Has(F::RestoreHealth)) return UI::SlotContent::HealthPotion(name, formID);
                        break;
                    case Context::ContextReason::LowMagicka:
                        if (f.Has(F::RestoreMagicka)) return UI::SlotContent::MagickaPotion(name, formID);
                        break;
                    case Context::ContextReason::LowStamina:
                        if (f.Has(F::RestoreStamina)) return UI::SlotContent::StaminaPotion(name, formID);
                        break;
                    default:
                        break;
                }
                if (f.Has(F::RestoreHealth)) {
                    return UI::SlotContent::HealthPotion(name, formID);
                }
                if (f.Has(F::RestoreMagicka)) {
                    return UI::SlotContent::MagickaPotion(name, formID);
                }
                if (f.Has(F::RestoreStamina)) {
                    return UI::SlotContent::StaminaPotion(name, formID);
                }
            }
            // For non-potion overrides, fall through to normal source-type logic
            // (don't default to Spell — weapons, soul gems, etc. need correct types)
        }

        if (assignment.IsWildcard()) {
            // Only use Wildcard type for spells/scrolls (UI styling + equippable via spell path).
            // Non-spell wildcards (weapons, potions, etc.) need their real SlotContentType
            // so EquipSlot routes them correctly.
            auto src = candidate.GetSourceType();
            if (src == Candidate::SourceType::Spell || src == Candidate::SourceType::Scroll) {
                return UI::SlotContent::Wildcard(name, confidence, formID);
            }
            // Fall through to normal source-type logic for non-spell wildcards
        }

        // Normal assignment - determine type based on candidate
        switch (candidate.GetSourceType()) {
            case Candidate::SourceType::Spell:
            case Candidate::SourceType::Scroll:
                return UI::SlotContent::Spell(name, confidence, formID);

            case Candidate::SourceType::Potion:
            case Candidate::SourceType::Food:
                // Check potion type for specific styling
                // R11: a potion (not food, not a poison) styled by the restore
                // it carries, read off the effect catalog (core/CapFacets.h).
                if (candidate.Is<Candidate::ItemCandidate>()) {
                    const auto subject = SlotClassifier::SubjectOf(candidate);
                    const auto f = subject.facets;
                    using F = Core::Facets::F;
                    if (subject.kind == Core::Effect::Kind::Potion) {
                        if (f.Has(F::RestoreHealth)) {
                            return UI::SlotContent::HealthPotion(name, formID);
                        }
                        if (f.Has(F::RestoreMagicka)) {
                            return UI::SlotContent::MagickaPotion(name, formID);
                        }
                        if (f.Has(F::RestoreStamina)) {
                            return UI::SlotContent::StaminaPotion(name, formID);
                        }
                    }
                }
                // 0.24.74: a poison or oil has its own style (acid green); all
                // other consumables (food; resist, buff, cure potions) the
                // generic Potion (beige), not the health red.
                if (candidate.Is<Candidate::ItemCandidate>() &&
                    SlotClassifier::SubjectOf(candidate).kind == Core::Effect::Kind::Poison) {
                    return UI::SlotContent::Poison(name, formID);
                }
                return UI::SlotContent::Potion(name, formID);

            case Candidate::SourceType::Weapon:
                // Check if melee or ranged. uniqueID travels with the weapon
                // for the same reason it does with apparel below: the registry
                // tracks inventory stacks, so a recommendation can be about the
                // tempered Iron Dagger specifically, and EquipWeapon has to be
                // told which one rather than left to the engine.
                if (candidate.Is<Candidate::WeaponCandidate>()) {
                    const auto& weapon = candidate.As<Candidate::WeaponCandidate>();
                    // The weapon's own type (a form fact), not the old weapon tag.
                    if (weapon.type == Weapon::WeaponType::Bow || weapon.type == Weapon::WeaponType::Crossbow ||
                        weapon.type == Weapon::WeaponType::Staff) {
                        return UI::SlotContent::RangedWeapon(name, formID, candidate.GetUniqueID());
                    }
                }
                return UI::SlotContent::MeleeWeapon(name, formID, candidate.GetUniqueID());

            case Candidate::SourceType::Staff:
                return UI::SlotContent::RangedWeapon(name, formID, candidate.GetUniqueID());

            case Candidate::SourceType::Ammo:
                return UI::SlotContent::Ammo(name, formID);

            case Candidate::SourceType::SoulGem:
                return UI::SlotContent::SoulGem(name, formID);

            case Candidate::SourceType::Apparel:
                // uniqueID as well as formID: two player-enchanted copies of one
                // base form share a formID, and EquipApparel needs to know which
                // stack the widget is actually offering.
                return UI::SlotContent::Apparel(name, formID, candidate.GetUniqueID());

            case Candidate::SourceType::Torch:
                return UI::SlotContent::Torch(name, formID);

            default:
                return UI::SlotContent::Spell(name, confidence, formID);
        }
    }

    /// The slot content the hotkeys and the widget act on, flagged when it is
    /// an override: the press grace must never take an urgent item back off
    /// the key the player is pressing (EquipManager::ResolvePressGrace).
    [[nodiscard]] inline UI::SlotContent ToSlotContent(const SlotAssignment& assignment)
    {
        UI::SlotContent content = ToSlotContentBody(assignment);
        content.isOverride = assignment.IsOverride() && !content.IsEmpty() && !content.IsNoMatch();
        return content;
    }

    /// Enrich slot assignments with visual state flags (override, wildcard,
    /// confirmed, expiring) based on lock timers and assignment history.
    /// Call after SlotLocker::ApplyLocks(). Uses a single lock snapshot rather
    /// than per-slot locker queries (which would take up to 3 acquisitions each).
    inline void ComputeVisualStates(
        SlotAssignments& assignments,
        const SlotAssignments& rawAssignments,
        const SlotLocker& locker)
    {
        // Expiring threshold: show pulse during last 40% of lock duration
        // (e.g., 3s lock → pulse starts at 1.2s remaining)
        const float lockDurationMs = locker.GetConfig().lockDurationMs;
        const float EXPIRING_THRESHOLD_MS = lockDurationMs * 0.4f;

        const auto lockSnapshot = locker.GetLockSnapshot();
        const size_t lockCount = lockSnapshot.size();

        for (size_t i = 0; i < assignments.size(); ++i) {
            auto& assignment = assignments[i];

            // Priority 1: Override/Wildcard (highest visual priority)
            if (assignment.IsOverride()) {
                assignment.visualState = SlotVisualState::Override;
                continue;
            }
            if (assignment.IsWildcard()) {
                assignment.visualState = SlotVisualState::Wildcard;
                continue;
            }

            // Skip empty slots
            if (assignment.IsEmpty()) {
                assignment.visualState = SlotVisualState::Normal;
                continue;
            }

            const size_t slot = assignment.slotIndex;
            const SlotLocker::SlotLockView* lock =
                slot < lockCount ? &lockSnapshot[slot] : nullptr;

            // Priority 2: Confirmed (re-evaluated to same item)
            if (lock && assignment.formID != 0 &&
                lock->hadContent && lock->previousFormID == assignment.formID) {
                assignment.visualState = SlotVisualState::Confirmed;
                continue;
            }

            // Priority 3: Expiring (lock about to expire AND content will change)
            if (lock && lock->isLocked &&
                lock->remainingMs > 0.0f && lock->remainingMs <= EXPIRING_THRESHOLD_MS) {
                const bool contentWillChange = (i < rawAssignments.size() &&
                    rawAssignments[i].formID != 0 &&
                    rawAssignments[i].formID != assignment.formID);

                if (contentWillChange) {
                    assignment.visualState = SlotVisualState::Expiring;
                    logger::debug("[VisualState] Slot {} set to EXPIRING ({:.0f}ms remaining, {} -> {})",
                        i, lock->remainingMs, assignment.name,
                        i < rawAssignments.size() ? rawAssignments[i].name : "empty");
                    continue;
                }
            }

            // Default: normal state (no special effect)
            assignment.visualState = SlotVisualState::Normal;
        }

        // Log visual state summary (non-normal states only) — one condensed line
        if (spdlog::default_logger()->should_log(spdlog::level::debug)) {
            std::string visualSummary;
            for (size_t i = 0; i < assignments.size(); ++i) {
                const auto& assignment = assignments[i];
                if (!assignment.IsEmpty() && assignment.visualState != SlotVisualState::Normal) {
                    if (!visualSummary.empty()) visualSummary += ", ";
                    visualSummary += fmt::format("{}:{}({})",
                        i, SlotVisualStateToString(assignment.visualState), assignment.name);
                }
            }
            // Dedup: only log when the visual state actually changes
            // NOTE: Single-threaded (called from update thread only)
            static std::string s_lastVisualSummary;
            if (visualSummary != s_lastVisualSummary) {
                if (!visualSummary.empty()) {
                    logger::debug("[VisualState] {}", visualSummary);
                }
                s_lastVisualSummary = visualSummary;
            }
        }
    }

    // NOTE: the subtext explanation label moved to the display layer —
    // Display::DeriveExplanationLabel in display/ExplanationLabel.h (#9/#10).

}  // namespace Huginn::Slot
