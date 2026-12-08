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
//      "menu (just closed)" when one of THOSE closed, not the magic menu)
//      and no transfer menu was (barter, container, gift);
//   2. that poison newly appeared on a weapon in either hand (the bow is a
//      right-hand weapon): the hand's ExtraPoison, which the player sees in
//      the inventory, so fair to read.
// A drop no weapon took within WINDOW_MS is not a pick (a script removing
// it, a mod's own use); a weapon taking a poison with no menu drop behind it
// (an auto-poison mod, a Huginn key's poison, whose drop its own pending
// selection already confirmed) is not one either.
//
// ONE APPLICATION, ONE PICK. LoreRim's Dual Wield Poisoning (DWP_Script):
// once the right weapon is poisoned, with a weapon in each hand and the left
// one bare, it coats the left with the same poison and removes one more --
// on the same scan or a scan later, still inside the menu. That is the same
// application. After a pick of a poison (or a Huginn key's pick of one: its
// drop confirmed its own selection, NoteOtherPick), the same poison arriving
// on the OTHER hand, and then one more drop of it, are absorbed into it,
// while the absorb lasts: WINDOW_MS after the pick, kept open while an item
// menu is (NoteMenuOpen), so the whole visit and WINDOW_MS after it.
// Absorbed: one other-hand coat (any hand, up to two, when the picked hand
// is not known), then one drop -- only once a coat was absorbed (the script
// coats before it removes), and none when the pick's own drop already
// counted two (both removals on one scan). A coat on the picked hand itself
// (a weapon swapped in and poisoned again) is never absorbed, so that is a
// new pick. Each absorbed fact leaves a Note for the log.
//
// "Newly" (Applied): the hand's poison is this one now, and it was not
// already there on the same weapon with at least as many charges. A coat
// already on the blade loses charges with hits; re-applying the same poison
// to a full coat is not seen (one pick missed, never a false one).
//
// Not heard (known gaps): a poison applied from a vanilla favourites hotkey
// or from one of the player's own Wheeler wheels -- they apply poisons too,
// but with no menu behind the drop they look like a script and stay
// unrecorded; and a poison gained in the last 30 s (the item registry adds
// new forms at its reconcile; the weapon-arrival branch adds them on the
// delta scan).
//
// Times are milliseconds on any steady clock the caller likes. Pure:
// standard library only (src/core/README.md).
// =============================================================================

#include <algorithm>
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
        NoMenu,         // no input behind it (a script, an auto-poison mod)
        OtherInput,     // the magic menu (open or just closed), a vanilla hotkey, a
                        // Wheeler wheel. The hotkey and the player's own wheels DO
                        // apply poisons: a known gap, not recorded (see the header)
        TransferMenu,   // barter, container or gift menu open: it changed hands
    };

    /// May a poison's unexplained count drop be a poison applied from a menu?
    /// `itemMenuJustClosed`: the inventory or favourites menu closed inside the
    /// just-closed window (the via alone also covers the magic menu).
    [[nodiscard]] constexpr DropVerdict JudgeDrop(std::string_view via, bool transferMenuOpen,
                                                  bool itemMenuJustClosed) noexcept
    {
        if (transferMenuOpen) return DropVerdict::TransferMenu;
        if (via.empty()) return DropVerdict::NoMenu;
        if (via == kInventoryVia || via == kFavoritesVia) return DropVerdict::Candidate;
        if (via == kJustClosedVia && itemMenuJustClosed) return DropVerdict::Candidate;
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

        /// A fact folded into an earlier pick of the same poison.
        struct Note
        {
            std::uint32_t poison = 0;
            bool drop = false;   // a drop; else a hand's new coat
            bool left = false;   // the coat's hand
        };

        /// The hands as read now. The first read after Reset or Unreadable
        /// is the baseline: nothing on it counts as applied.
        void Observe(std::int64_t nowMs, const HandPoison& right, const HandPoison& left)
        {
            if (known_) {
                if (Applied(right_, right, right.poison)) AddApplication(nowMs, right.poison, right.weapon, false);
                if (Applied(left_, left, left.poison)) AddApplication(nowMs, left.poison, left.weapon, true);
            }
            right_ = right;
            left_ = left;
            known_ = true;
        }

        /// The hands could not be read (a load, the post-load window): the
        /// next read is a new baseline.
        void Unreadable() noexcept { known_ = false; }

        /// An item menu (inventory, favourites) is open now: the absorbs
        /// last the whole visit and WINDOW_MS after it.
        void NoteMenuOpen(std::int64_t nowMs)
        {
            for (auto& a : absorbs_) a.untilMs = std::max(a.untilMs, nowMs + WINDOW_MS);
        }

        /// A poison's count drop (of `count`) that confirmed a pending
        /// selection (a Huginn key's poison): that pick's own coat, and what
        /// Dual Wield Poisoning adds to it, are not a menu pick.
        void NoteOtherPick(std::int64_t nowMs, std::uint32_t poison, std::int32_t count = 1)
        {
            if (poison == 0) return;
            Expire(nowMs);
            // Its own coat, if already seen (right hand first, as read): the
            // picked hand is then known.
            for (auto it = applied_.begin(); it != applied_.end(); ++it) {
                if (it->poison == poison) {
                    const Application own = *it;
                    applied_.erase(it);
                    StartAbsorb(nowMs, poison, true, own.left, count);
                    return;
                }
            }
            StartAbsorb(nowMs, poison, false, false, count);
        }

        /// A poison's count dropped (by `count`) with JudgeDrop's Candidate verdict.
        void OnDrop(std::int64_t nowMs, std::uint32_t poison, std::string via, std::int32_t count = 1)
        {
            if (poison == 0) return;
            Expire(nowMs);
            for (auto& a : absorbs_) {
                if (a.poison == poison && a.drops > 0 && a.coatsFolded > 0) {
                    --a.drops;
                    notes_.push_back({ poison, true, false });
                    return;
                }
            }
            drops_.push_back({ poison, std::move(via), nowMs, count });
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
                    const Application app = *a;
                    const std::int32_t count = d->count;
                    picks.push_back({ d->poison, std::move(d->via), app.weapon, app.left });
                    applied_.erase(a);
                    d = drops_.erase(d);
                    StartAbsorb(nowMs, app.poison, true, app.left, count);
                } else if (nowMs - d->atMs > WINDOW_MS) {
                    if (unmatched) unmatched->push_back(d->poison);
                    d = drops_.erase(d);
                } else {
                    ++d;
                }
            }
            Expire(nowMs);
            return picks;
        }

        /// The facts absorbed since the last call (for the log).
        [[nodiscard]] std::vector<Note> TakeNotes() { return std::exchange(notes_, {}); }

        /// A load or a reset: nothing carries over.
        void Reset()
        {
            drops_.clear();
            applied_.clear();
            absorbs_.clear();
            notes_.clear();
            known_ = false;
            right_ = {};
            left_ = {};
        }

        [[nodiscard]] bool Idle() const noexcept
        {
            return drops_.empty() && applied_.empty() && absorbs_.empty() && notes_.empty();
        }

    private:
        struct Drop
        {
            std::uint32_t poison = 0;
            std::string via;
            std::int64_t atMs = 0;
            std::int32_t count = 1;
        };
        struct Application
        {
            std::uint32_t poison = 0;
            std::uint32_t weapon = 0;
            bool left = false;
            std::int64_t atMs = 0;
        };
        /// What a pick of `poison` still folds in.
        struct Absorb
        {
            std::uint32_t poison = 0;
            bool handKnown = false;   // the picked hand is known: only the other one's coat
            bool left = false;        // the picked hand
            int coats = 0;            // new coats still to fold in
            int drops = 0;            // drops still to fold in (after a coat)
            std::int64_t untilMs = 0;
            int coatsFolded = 0;      // coats folded in so far
        };

        [[nodiscard]] bool Absorbs(const Absorb& a, std::uint32_t poison, bool left) const noexcept
        {
            return a.poison == poison && a.coats > 0 && !(a.handKnown && a.left == left);
        }

        void AddApplication(std::int64_t nowMs, std::uint32_t poison, std::uint32_t weapon, bool left)
        {
            Expire(nowMs);
            for (auto& a : absorbs_) {
                if (Absorbs(a, poison, left)) {
                    --a.coats;
                    ++a.coatsFolded;
                    notes_.push_back({ poison, false, left });
                    return;
                }
            }
            applied_.push_back({ poison, weapon, left, nowMs });
        }

        /// A pick of `poison` was made (on `left` when `handKnown`), its drop
        /// counting `dropCount`: fold in the coats already waiting (the same
        /// scan), then the coats and the drop to come.
        void StartAbsorb(std::int64_t nowMs, std::uint32_t poison, bool handKnown, bool left, std::int32_t dropCount)
        {
            Absorb a;
            a.poison = poison;
            a.handKnown = handKnown;
            a.left = left;
            a.coats = handKnown ? 1 : 2;
            a.drops = dropCount >= 2 ? 0 : 1;
            a.untilMs = nowMs + WINDOW_MS;
            for (auto it = applied_.begin(); it != applied_.end() && a.coats > 0;) {
                if (Absorbs(a, it->poison, it->left)) {
                    --a.coats;
                    ++a.coatsFolded;
                    notes_.push_back({ it->poison, false, it->left });
                    it = applied_.erase(it);
                } else {
                    ++it;
                }
            }
            absorbs_.push_back(a);
        }

        void Expire(std::int64_t nowMs)
        {
            std::erase_if(applied_, [&](const Application& a) { return nowMs - a.atMs > WINDOW_MS; });
            std::erase_if(absorbs_, [&](const Absorb& a) {
                return nowMs > a.untilMs || (a.coats == 0 && a.drops == 0);
            });
        }

        std::vector<Drop> drops_;
        std::vector<Application> applied_;
        std::vector<Absorb> absorbs_;
        std::vector<Note> notes_;
        HandPoison right_{};
        HandPoison left_{};
        bool known_ = false;
    };
}
