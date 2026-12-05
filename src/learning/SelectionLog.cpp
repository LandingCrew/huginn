#include "SelectionLog.h"
#include "PipelineStateCache.h"

#include <format>
#include <string>

namespace Huginn::Learning
{
    namespace
    {
        using Row = PipelineStateCache::ScoreRow;

        std::string RankString(const Row* row)
        {
            if (!row) return "-";
            if (row->rank >= PipelineStateCache::kUnrankedTail) return "tail";
            return std::to_string(row->rank);
        }

        std::string ScoreString(const Row* row)
        {
            return row && !row->isRememberedOnly ? std::format("{:+.2f}", row->score) : std::string("-");
        }

        std::string FormName(RE::FormID formID)
        {
            const auto* form = RE::TESForm::LookupByID(formID);
            const char* name = form ? form->GetName() : nullptr;
            return (name && *name) ? name : "?";
        }

        std::string_view TypeMark(Slot::AssignmentType type)
        {
            switch (type) {
            case Slot::AssignmentType::Override:   return " [O]";
            case Slot::AssignmentType::Wildcard:   return " [W]";
            case Slot::AssignmentType::Remembered: return " [R]";
            default:                               return "";
            }
        }
    }

    void SelectionLog::LogConfirmed(const EquipEvent& event, const char* how)
    {
        const auto& snap = event.shown;
        const Row* chosen = snap.Find(event.formID);

        // What the choice displaced: the best-ranked item shown for the same
        // slot class that was not chosen.
        const PipelineStateCache::ShownSlot* over = nullptr;
        const Row* overRow = nullptr;
        if (chosen) {
            for (const auto& s : snap.shown) {
                if (s.formID == event.formID) continue;
                const Row* row = snap.Find(s.formID);
                if (!row || row->slotClass != chosen->slotClass) continue;
                if (!overRow || row->rank < overRow->rank) {
                    over = &s;
                    overRow = row;
                }
            }
        }

        const std::string scorePart = chosen
            ? std::format("rank={} mu={}", RankString(chosen), ScoreString(chosen))
            : event.notCandidate.empty()
                ? std::string("not a candidate")
                : std::format("not a candidate filtered_by={}", event.notCandidate);   // 0.23.46
        const std::string overPart = over
            ? std::format("{:08X} '{}'", over->formID, over->name)
            : std::string("-");

        logger::info("[Selection] Confirmed {:08X} '{}' src={} via={}{}{} kind={} ({}, {:.0f}ms) "
                     "{} class={} over={} shown={} page={} age={:.0f}ms gen={}"sv,
            event.formID, FormName(event.formID), EquipSourceToString(event.source), event.via,
            event.attribution.empty() ? ""sv : " case="sv, event.attribution,
            SelectionKindToString(event.kind), how, event.confirmMs,
            scorePart,
            chosen ? Slot::SlotClassificationToString(chosen->slotClass) : "-"sv,
            overPart, snap.shown.size(), snap.page, snap.ageMs, event.loadGeneration);

        for (const auto& s : snap.shown) {
            const Row* row = snap.Find(s.formID);
            const char mark = (s.formID == event.formID) ? '*'
                : (chosen && row && row->slotClass == chosen->slotClass) ? '='
                : ' ';
            // debug, not info: one line per shown slot is per-item detail
            // (CLAUDE.md logging levels).
            logger::debug("[Selection]   s{} {} {:08X} '{}'{} class={} rank={} mu={}"sv,
                s.slotIndex, mark, s.formID, s.name, TypeMark(s.type),
                row ? Slot::SlotClassificationToString(row->slotClass) : "-"sv,
                RankString(row), ScoreString(row));
        }
    }
}
