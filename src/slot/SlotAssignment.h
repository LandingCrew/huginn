#pragma once

#include "learning/ScoredCandidate.h"
#include "SlotConfig.h"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Huginn::Slot
{
    // =============================================================================
    // ASSIGNMENT TYPE
    // =============================================================================
    // Indicates how a candidate was assigned to a slot, which affects
    // display styling and debugging.
    // =============================================================================

    enum class AssignmentType : uint8_t
    {
        Empty,      // Slot has no content
        Normal,     // Standard ranked assignment (on SlotScore(): the choice score)
        Override,   // Forced by override condition (critical health, etc.)
        Wildcard,   // Exploration pick (blue styling in widget)
        Remembered, // What pressing this slot took off (Remembrance.h): not ranked
    };

    [[nodiscard]] inline constexpr std::string_view AssignmentTypeToString(AssignmentType t) noexcept
    {
        switch (t) {
            case AssignmentType::Empty:    return "Empty";
            case AssignmentType::Normal:   return "Normal";
            case AssignmentType::Override: return "Override";
            case AssignmentType::Wildcard: return "Wildcard";
            case AssignmentType::Remembered: return "Remembered";
            default:                       return "Unknown";
        }
    }

    // =============================================================================
    // VISUAL STATE
    // =============================================================================
    // Drives per-slot animation effects in the UI. Computed by the pipeline
    // based on slot lifecycle (lock state, override priority, wildcard status).
    // =============================================================================

    enum class SlotVisualState : uint8_t
    {
        Normal      = 0,  // Default - no special effect
        Confirmed   = 1,  // Re-evaluated, same item (single flash)
        Expiring    = 2,  // Lock about to expire, content will change (slow pulse)
        Override    = 3,  // Override triggered (slide + flash, highest priority)
        Wildcard    = 4   // Wildcard exploration (same visual as Override)
    };

    [[nodiscard]] inline constexpr std::string_view SlotVisualStateToString(SlotVisualState s) noexcept
    {
        switch (s) {
            case SlotVisualState::Normal:    return "Normal";
            case SlotVisualState::Confirmed: return "Confirmed";
            case SlotVisualState::Expiring:  return "Expiring";
            case SlotVisualState::Override:  return "Override";
            case SlotVisualState::Wildcard:  return "Wildcard";
            default:                         return "Unknown";
        }
    }

    // =============================================================================
    // SLOT ASSIGNMENT
    // =============================================================================
    // The result of allocating a candidate to a slot. Contains everything
    // the widget/wheeler needs to display the slot.
    // =============================================================================

    struct SlotAssignment
    {
        size_t slotIndex = 0;                       // Which slot (0 = top/first)
        AssignmentType type = AssignmentType::Empty;
        SlotClassification classification = SlotClassification::Regular;  // Slot's classification

        // The assigned candidate (nullopt if empty)
        std::optional<Scoring::ScoredCandidate> candidate;

        // Quick-access fields (cached from candidate for efficiency)
        RE::FormID formID = 0;
        // Which inventory STACK this assignment is about, when that is knowable
        // (weapons and apparel; 0 everywhere else, and for plain stock that the
        // game never gave an ExtraUniqueID). The registry tracks stacks, so a
        // recommendation can be about the tempered Iron Dagger specifically --
        // the widget already carries this through to EquipWeapon, and SlotLocker
        // needs it to tell one instance's lock from the other's.
        uint16_t uniqueID = 0;
        std::string name;
        // What the slot code ranked it on (ScoredCandidate::SlotScore): any
        // sign. An override carries Core::kPinnedScore (+inf), an empty slot
        // Core::kUnrankedScore (-inf); neither is ever compared.
        Core::SlotScore score = Core::kUnrankedScore;

        // Pre-computed subtext label for Wheeler display.
        // Set by pipeline (overrides, lock timers, explanations).
        // Empty string = no subtext.
        std::string subtextLabel;

        // Visual state for UI animation (computed by pipeline)
        SlotVisualState visualState = SlotVisualState::Normal;

        // A home-key move: this item reaching the key it claimed (a returner,
        // or one that waited out an override), or the gap-filler it swapped
        // out. SlotLocker lets go of a lock still holding it in its old slot,
        // when its new slot will show it, so the move lands in one run.
        // Other seating moves wait out the lock.
        bool seatMoved = false;

        // 0.24.61: the effect repeat discount decided this placement
        // (Core::SlotAlloc::SlotState::byEffect): the fill or the hold would
        // have put another item here without it. SlotLocker counts the change
        // it leads to under the heartbeat's `effect` cause.
        bool effectRepeat = false;

        // =======================================================================
        // FACTORY METHODS
        // =======================================================================

        static SlotAssignment Empty(size_t index, SlotClassification classification)
        {
            // The score is stated, not left to a trailing positional slot: R8.4
            // removed `utility` from in front of it, and a stale trailing 0.0f
            // then filled `score` (empty slots scored 0, not -inf).
            return { index, AssignmentType::Empty, classification, std::nullopt, 0, 0, "", Core::kUnrankedScore };
        }

        static SlotAssignment FromCandidate(
            size_t index,
            SlotClassification classification,
            const Scoring::ScoredCandidate& sc,
            AssignmentType assignType = AssignmentType::Normal)
        {
            return {
                index,
                assignType,
                classification,
                sc,
                sc.GetFormID(),
                sc.GetUniqueID(),
                std::string(sc.GetName()),
                sc.SlotScore()
            };
        }

        // =======================================================================
        // QUERY METHODS
        // =======================================================================

        [[nodiscard]] bool IsEmpty() const noexcept { return type == AssignmentType::Empty; }
        [[nodiscard]] bool IsOverride() const noexcept { return type == AssignmentType::Override; }
        [[nodiscard]] bool IsWildcard() const noexcept { return type == AssignmentType::Wildcard; }
        [[nodiscard]] bool IsRemembered() const noexcept { return type == AssignmentType::Remembered; }
        // Placed by a rule for THIS slot rather than by the ranking: seating
        // neither moves it nor gives it a seat, and dedup keeps it.
        [[nodiscard]] bool IsPinned() const noexcept { return IsOverride() || IsRemembered(); }
        [[nodiscard]] bool HasCandidate() const noexcept { return candidate.has_value(); }

        // Get source type (Spell, Potion, etc.) - returns Spell if empty
        [[nodiscard]] Candidate::SourceType GetSourceType() const noexcept
        {
            if (candidate) {
                return candidate->GetSourceType();
            }
            return Candidate::SourceType::Spell;  // Default
        }
    };

    // =============================================================================
    // SLOT ASSIGNMENTS COLLECTION
    // =============================================================================

    using SlotAssignments = std::vector<SlotAssignment>;

}  // namespace Huginn::Slot
