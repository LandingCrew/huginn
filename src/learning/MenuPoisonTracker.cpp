#include "MenuPoisonTracker.h"
#include "ExternalEquipLearner.h"
#include "PlayerInputGate.h"
#include "SelectionLogV3.h"
#include "core/MenuPoisonPick.h"

#include <chrono>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Huginn::Learning::MenuPoisonTracker
{
    namespace
    {
        namespace MP = Core::MenuPoison;

        std::mutex g_mutex;
        MP::Matcher g_matcher;

        std::int64_t NowMs()
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        std::string FormName(RE::FormID formID)
        {
            const auto* form = RE::TESForm::LookupByID(formID);
            const char* name = form ? form->GetName() : nullptr;
            return (name && *name) ? name : "?";
        }

        // A hand's weapon and the poison on its worn stack. The hand's own
        // worn marker is preferred (two copies of one sword, one in each hand,
        // are two extra lists of one entry), then the other one, then the
        // first list. GetEquippedEntryData is the call PR #41's bisect
        // cleared; WeaponRegistry reads charge through it the same way.
        MP::HandPoison ReadHand(RE::PlayerCharacter* player, bool left)
        {
            MP::HandPoison h;
            const auto* obj = player->GetEquippedObject(left);
            const auto* weapon = obj ? obj->As<RE::TESObjectWEAP>() : nullptr;
            if (!weapon) return h;
            h.weapon = weapon->GetFormID();

            RE::InventoryEntryData* entry = player->GetEquippedEntryData(left);
            if (!entry || !entry->extraLists) return h;
            RE::ExtraDataList* own = nullptr;
            RE::ExtraDataList* other = nullptr;
            RE::ExtraDataList* first = nullptr;
            for (auto* xl : *entry->extraLists) {
                if (!xl) continue;
                if (!first) first = xl;
                const bool wornRight = xl->HasType<RE::ExtraWorn>();
                const bool wornLeft = xl->HasType<RE::ExtraWornLeft>();
                if (left ? wornLeft : wornRight) {
                    own = xl;
                    break;
                }
                if (!other && (wornLeft || wornRight)) other = xl;
            }
            RE::ExtraDataList* xl = own ? own : other ? other : first;
            const auto* xp = xl ? xl->GetByType<RE::ExtraPoison>() : nullptr;
            if (xp && xp->poison) {
                h.poison = xp->poison->GetFormID();
                h.count = xp->count;
            }
            return h;
        }

        bool ItemMenuOpen()
        {
            auto* ui = RE::UI::GetSingleton();
            return ui && (ui->IsMenuOpen(RE::InventoryMenu::MENU_NAME) || ui->IsMenuOpen(RE::FavoritesMenu::MENU_NAME));
        }

        bool IsPoison(RE::FormID formID)
        {
            const auto* alch = RE::TESForm::LookupByID<RE::AlchemyItem>(formID);
            return alch && alch->IsPoison();
        }

        bool TransferMenuOpen()
        {
            auto* ui = RE::UI::GetSingleton();
            return ui && (ui->IsMenuOpen(RE::BarterMenu::MENU_NAME) || ui->IsMenuOpen(RE::ContainerMenu::MENU_NAME) ||
                          ui->IsMenuOpen(RE::GiftMenu::MENU_NAME));
        }
    }

    void ObserveHands(RE::PlayerCharacter* player)
    {
        // Read outside the lock; the reads are this thread's own.
        const bool readable = player && SelectionLogV3::IsInventoryExtraReadable();
        MP::HandPoison right, left;
        if (readable) {
            right = ReadHand(player, false);
            left = ReadHand(player, true);
        }
        const bool menuOpen = ItemMenuOpen();
        const auto now = NowMs();
        std::lock_guard lock(g_mutex);
        // An absorb (Dual Wield Poisoning's second dose) lasts the visit.
        if (menuOpen) g_matcher.NoteMenuOpen(now);
        if (!readable) {
            g_matcher.Unreadable();
            return;
        }
        g_matcher.Observe(now, right, left);
    }

    bool OnUnclaimedDrop(RE::FormID formID, std::string_view name, int32_t removed)
    {
        if (!IsPoison(formID)) return false;

        auto& gate = PlayerInputGate::GetSingleton();
        std::string via = gate.Explain(formID);
        const auto verdict = MP::JudgeDrop(via, TransferMenuOpen(), gate.ItemMenuJustClosed());
        if (verdict != MP::DropVerdict::Candidate) {
            logger::debug("[PoisonPick] {} ({:08X}) left the inventory, not a menu pick: {}"sv,
                name, formID, MP::ToString(verdict));
            return false;
        }
        logger::debug("[PoisonPick] {} ({:08X}) left the inventory via {}: waiting for a weapon to take it"sv,
            name, formID, via);
        std::lock_guard lock(g_mutex);
        g_matcher.OnDrop(NowMs(), formID, std::move(via), removed);
        return true;
    }

    void OnConfirmedDrop(RE::FormID formID, int32_t removed)
    {
        if (!IsPoison(formID)) return;
        std::lock_guard lock(g_mutex);
        g_matcher.NoteOtherPick(NowMs(), formID, removed);
    }

    void Resolve()
    {
        std::vector<MP::Matcher::Pick> picks;
        std::vector<std::uint32_t> unmatched;
        std::vector<MP::Matcher::Note> notes;
        {
            std::lock_guard lock(g_mutex);
            if (g_matcher.Idle()) return;
            picks = g_matcher.Take(NowMs(), &unmatched);
            notes = g_matcher.TakeNotes();
        }
        for (const auto formID : unmatched) {
            // A transition the player (or a mod) caused, and rare: info.
            logger::info("[PoisonPick] {:08X} '{}' left the inventory in a menu but no weapon took it: not a pick"sv,
                formID, FormName(formID));
        }
        for (auto& p : picks) {
            logger::info("[PoisonPick] {:08X} '{}' applied to {:08X} '{}' ({} hand) via {}: an outside pick"sv,
                p.poison, FormName(p.poison), p.weapon, FormName(p.weapon), p.left ? "left"sv : "right"sv, p.via);
            ExternalEquipLearner::GetSingleton().OnMenuPoison(p.poison, std::move(p.via));
        }
        for (const auto& n : notes) {
            // Dual Wield Poisoning's second dose: part of the pick before it.
            logger::info("[PoisonPick] {:08X} '{}': {} folded into the pick just made (one application)"sv,
                n.poison, FormName(n.poison),
                n.drop ? "a second dose left the inventory"sv
                       : (n.left ? "the left weapon took it too"sv : "the right weapon took it too"sv));
        }
    }

    void Reset()
    {
        std::lock_guard lock(g_mutex);
        g_matcher.Reset();
    }
}
