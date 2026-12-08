#pragma once

// =============================================================================
// MENU POISON PICK -- a poison applied from a menu is a pick (0.24.63)
// =============================================================================
// Applying a poison fires no TESEquipEvent, and outside picks were heard only
// through that event. So a poison put on a blade or a bow from the inventory
// or the favourites menu left the inventory (the item delta scan saw the count
// drop) with nothing pending, and was dropped: no [Selection] line, no v4
// decision, no [Reach] line, nothing learned (the ranger, 2026-12-07: three
// poisons applied in three InventoryMenu visits, none recorded). A Huginn
// key's poison was always heard: its press is pending when the count drops.
//
// The signal is two facts that must agree, read on the same delta scans:
//   1. the poison's count dropped for real (InventoryExitTracker claimed no
//      transfer: not sold, dropped, stored or given), with nothing pending
//      for it, while a menu that can apply a poison was open or had just
//      closed (PlayerInputGate's via: the inventory or favourites menu, or
//      "menu (just closed)") and no transfer menu was (barter, container,
//      gift);
//   2. that poison newly appeared on a weapon in either hand (the bow is a
//      right-hand weapon): the hand's ExtraPoison, which the player sees in
//      the inventory, so fair to read.
// A drop no weapon took within WINDOW_MS is not a pick (a script removing
// it, a mod's own use); a weapon taking a poison with no menu drop behind it
// (an auto-poison mod, a Huginn key's poison, whose drop its own pending
// selection already confirmed) is not one either.
//
// "Newly" (Applied): the hand's poison is this one now, and it was not
// already there on the same weapon with at least as many charges. A coat
// already on the blade loses charges with hits; re-applying the same poison
// to a full coat is not seen (one pick missed, never a false one).
//
// Times are milliseconds on any steady clock the caller likes. Pure:
// standard library only (src/core/README.md).
// =============================================================================

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Huginn::Core::MenuPoison
{
    /// One hand's weapon and the poison on it, as read from the hand's worn
    /// stack. All zero: an empty hand, a spell, or nothing read.
    struct HandPoison
    {
        std::uint32_t weapon = 0;   // the weapon's form
        std::uint32_t poison = 0;   // ExtraPoison's poison form, 0 = none
        std::uint32_t count = 0;    // charges left
    };

    /// Did `poison` go onto this hand between the two reads?
    [[nodiscard]] constexpr bool Applied(const HandPoison& before, const HandPoison& now,
                                         std::uint32_t poison) noexcept
    {
        if (poison == 0 || now.poison != poison) return false;
        const bool sameCoat = before.weapon == now.weapon && before.poison == poison;
        return !(sameCoat && now.count <= before.count);
    }

    /// PlayerInputGate's vias for the menus a poison can be applied from.
    inline constexpr std::string_view kInventoryVia = "inventory menu";
    inline constexpr std::string_view kFavoritesVia = "favorites menu";
    inline constexpr std::string_view kJustClosedVia = "menu (just closed)";

    enum class DropVerdict : std::uint8_t
    {
        Candidate,      // a menu that applies poisons: wait for a weapon to take it
        NoMenu,         // no menu input behind it (a script, an auto-poison mod)
        OtherInput,     // the magic menu, a hotkey, a wheel: none of them applies a poison
        TransferMenu,   // barter, container or gift menu open: it changed hands
    };

    /// May a poison's unexplained count drop be a poison applied from a menu?
    [[nodiscard]] constexpr DropVerdict JudgeDrop(std::string_view via, bool transferMenuOpen) noexcept
    {
        if (transferMenuOpen) return DropVerdict::TransferMenu;
        if (via.empty()) return DropVerdict::NoMenu;
        if (via == kInventoryVia || via == kFavoritesVia || via == kJustClosedVia) {
            return DropVerdict::Candidate;
        }
        return DropVerdict::OtherInput;
    }

    [[nodiscard]] constexpr std::string_view ToString(DropVerdict v) noexcept
    {
        switch (v) {
        case DropVerdict::Candidate:    return "candidate";
        case DropVerdict::NoMenu:       return "no menu input";
        case DropVerdict::OtherInput:   return "not a menu that applies poisons";
        case DropVerdict::TransferMenu: return "a barter, container or gift menu open";
        }
        return "?";
    }

    /// Pairs the menu drops with the hands' new poisons.
    class Matcher
    {
    public:
        /// A drop and its weapon's new poison are read on the same scan when
        /// the game applies both at once; the window covers a scan between.
        static constexpr std::int64_t WINDOW_MS = 2000;

        struct Pick
        {
            std::uint32_t poison = 0;
            std::string via;            // the drop's: the menu it came from
            std::uint32_t weapon = 0;   // the weapon that took it
            bool left = false;          // ... in the left hand
        };

        /// The hands as read now. The first read after Reset or Unreadable
        /// is the baseline: nothing on it counts as applied.
        void Observe(std::int64_t nowMs, const HandPoison& right, const HandPoison& left)
        {
            if (known_) {
                if (Applied(right_, right, right.poison)) {
                    applied_.push_back({ right.poison, right.weapon, false, nowMs });
                }
                if (Applied(left_, left, left.poison)) {
                    applied_.push_back({ left.poison, left.weapon, true, nowMs });
                }
            }
            right_ = right;
            left_ = left;
            known_ = true;
        }

        /// The hands could not be read (a load, the post-load window): the
        /// next read is a new baseline.
        void Unreadable() noexcept { known_ = false; }

        /// A poison's count dropped with JudgeDrop's Candidate verdict.
        void OnDrop(std::int64_t nowMs, std::uint32_t poison, std::string via)
        {
            if (poison == 0) return;
            drops_.push_back({ poison, std::move(via), nowMs });
        }

        /// Matched picks, oldest drop first. Drops and applications older than
        /// WINDOW_MS are forgotten; the drops among them go to `unmatched`.
        [[nodiscard]] std::vector<Pick> Take(std::int64_t nowMs, std::vector<std::uint32_t>* unmatched = nullptr)
        {
            std::vector<Pick> picks;
            for (auto d = drops_.begin(); d != drops_.end();) {
                auto a = applied_.begin();
                for (; a != applied_.end(); ++a) {
                    const std::int64_t gap = a->atMs > d->atMs ? a->atMs - d->atMs : d->atMs - a->atMs;
                    if (a->poison == d->poison && gap <= WINDOW_MS) break;
                }
                if (a != applied_.end()) {
                    picks.push_back({ d->poison, std::move(d->via), a->weapon, a->left });
                    applied_.erase(a);
                    d = drops_.erase(d);
                } else if (nowMs - d->atMs > WINDOW_MS) {
                    if (unmatched) unmatched->push_back(d->poison);
                    d = drops_.erase(d);
                } else {
                    ++d;
                }
            }
            std::erase_if(applied_, [&](const Application& a) { return nowMs - a.atMs > WINDOW_MS; });
            return picks;
        }

        /// A load or a reset: nothing carries over.
        void Reset()
        {
            drops_.clear();
            applied_.clear();
            known_ = false;
            right_ = {};
            left_ = {};
        }

        [[nodiscard]] bool Idle() const noexcept { return drops_.empty() && applied_.empty(); }

    private:
        struct Drop
        {
            std::uint32_t poison = 0;
            std::string via;
            std::int64_t atMs = 0;
        };
        struct Application
        {
            std::uint32_t poison = 0;
            std::uint32_t weapon = 0;
            bool left = false;
            std::int64_t atMs = 0;
        };

        std::vector<Drop> drops_;
        std::vector<Application> applied_;
        HandPoison right_{};
        HandPoison left_{};
        bool known_ = false;
    };
}
