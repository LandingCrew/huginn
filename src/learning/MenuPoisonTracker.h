#pragma once

#include <string_view>

namespace Huginn::Learning::MenuPoisonTracker
{
    // =========================================================================
    // MENU POISON TRACKER (0.24.63) - a poison applied from a menu is a pick
    // =========================================================================
    // Applying a poison fires no TESEquipEvent, so ExternalEquipListener never
    // hears it, and its count drop reached HandleConsumption (UpdateLoop.cpp)
    // with nothing pending: dropped, nothing learned (the ranger, 2026-12-07).
    //
    // The game side of core/MenuPoisonPick.h. On each item delta scan:
    //   - ObserveHands, before the drops: each hand's weapon and the poison
    //     on its worn stack (ExtraPoison; the bow is the right hand). Read
    //     only when inventory extra data may be (SelectionLogV3::
    //     IsInventoryExtraReadable); otherwise the next read is a baseline.
    //   - OnUnclaimedDrop, from HandleConsumption: a real count drop (no
    //     transfer claimed it: InventoryExitTracker) with no selection behind
    //     it. Held when it is a poison and PlayerInputGate says the inventory
    //     or favourites menu is open or just closed, and no barter, container
    //     or gift menu is open (core JudgeDrop).
    //   - Resolve, after the drops: a held drop and its poison newly on a
    //     weapon pair into a pick, handed to ExternalEquipLearner::
    //     OnMenuPoison (src External, via the menu at the drop): the same
    //     context, case, [Reach] line and learning as an outside potion drink.
    //     A drop no weapon took within 2 s is not a pick (logged).
    //     "menu (just closed)" counts only when the inventory or favourites
    //     menu closed (PlayerInputGate::ItemMenuJustClosed), not the magic
    //     menu.
    //
    // One application, one pick (core/MenuPoisonPick.h): LoreRim's Dual Wield
    // Poisoning coats the bare left weapon with the same poison and removes
    // one more; that coat and drop are folded into the pick before them, a
    // menu's or a Huginn key's (OnConfirmedDrop: the key's pending selection
    // takes its own count drop first, so OnUnclaimedDrop never sees it).
    //
    // Thread: the update loop (one tick at a time: UpdateLoop.cpp, THREADS
    // above OnUpdate) and Reset (a load, `hg reset all`); a mutex guards the
    // state. The learner is called outside it.
    // =========================================================================

    /// The delta scan, before its drops: the hands' poisons now.
    void ObserveHands(RE::PlayerCharacter* player);

    /// A real count drop of `formID` (by `removed`) that confirmed nothing.
    /// True when it was held as a possible poison application (or folded into
    /// an earlier pick of it: Dual Wield Poisoning's second dose).
    bool OnUnclaimedDrop(RE::FormID formID, std::string_view name, int32_t removed);

    /// A real count drop of `formID` (by `removed`) that confirmed a pending
    /// selection (a Huginn key's poison): Dual Wield Poisoning's second dose
    /// that follows it is that pick, not a menu pick.
    void OnConfirmedDrop(RE::FormID formID, int32_t removed);

    /// After the delta scan's drops: record the picks, forget what expired.
    void Resolve();

    /// A game load or `hg reset all`: nothing carries over.
    void Reset();
}
