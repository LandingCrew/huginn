#pragma once

// =============================================================================
// GEAR PUT-BACK (0.24.64) -- the armour that skill gear took off
// =============================================================================
// Skill gear (core/SkillGear.h) that goes on takes something off. Once none of
// its skills is held (HeldSkills: for kIdleMs), the piece it took off is
// offered back, until the gear comes off, the piece goes back on, or it leaves
// the inventory. When one piece of gear takes off two (a hood and a circlet),
// the first to go back on takes the gear off, so only that one comes back.
//
// The two offers cannot trade places forever: skill gear is offered only with
// one of its skills held, what it took off only with none, and putting that
// back on remembers nothing (the undo). Tests: tests/core/SkillGearTests.cpp.
//
// The engine's unequip and equip events come in either order, so a piece came
// off "for" another when the two events are within kPairMs and their biped slots
// overlap. A replaced piece of skill gear hands on what IT took off: the plain
// armour under both stays the one to go back to. Skill gear replaced by gear
// for the same skills is outgrown, and not remembered.
//
// Not thread-safe (apparel/ApparelRegistry holds the lock). Times are
// milliseconds on one steady clock. Pure: standard library only
// (src/core/README.md).
// =============================================================================

#include "core/SkillGear.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace Huginn::Core::SkillGear
{
    inline constexpr std::int64_t kPairMs = 1500;   // an off and an on this close are one swap

    struct Piece
    {
        std::uint32_t form = 0;
        std::uint16_t uid = 0;     // ExtraUniqueID, 0 when none
        std::uint32_t slots = 0;   // biped slot mask
    };

    /// The same stack; a uniqueID of 0 on either side matches any (a piece
    /// gains its uniqueID when it is first worn).
    [[nodiscard]] constexpr bool SameStack(std::uint32_t formA, std::uint16_t uidA, std::uint32_t formB,
                                           std::uint16_t uidB) noexcept
    {
        return formA == formB && (uidA == uidB || uidA == 0 || uidB == 0);
    }
    [[nodiscard]] constexpr bool SameStack(const Piece& a, const Piece& b) noexcept
    {
        return SameStack(a.form, a.uid, b.form, b.uid);
    }

    /// Is this inventory stack the remembered piece? Exact once the piece has a
    /// uniqueID: a player-enchanted ring leaves one, and the plain rings beside
    /// it carry 0. (Events stay on SameStack: they can arrive without one.)
    [[nodiscard]] constexpr bool IsPiece(const Piece& piece, std::uint32_t form, std::uint16_t uid) noexcept
    {
        return piece.form == form && (piece.uid == 0 || piece.uid == uid);
    }

    class PutBack
    {
    public:
        enum class What : std::uint8_t
        {
            Remembered,   // `gear` took `off` off
            GearOff,      // ended: the gear came off
            BackOn,       // ended: the piece is worn again
            Gone,         // ended: the piece left the inventory
        };
        struct Note
        {
            What what = What::Remembered;
            Piece gear, off;
        };

        /// A piece went on. `skills`: the skills it fortifies, 0 for anything
        /// that is not skill gear.
        void OnEquip(const Piece& p, Mask skills, std::int64_t nowMs)
        {
            Prune(nowMs);
            for (auto& pair : pairs_) {
                if (pair.end != End::BackOn && SameStack(pair.off, p)) {
                    pair.end = End::BackOn;
                    pair.endedMs = nowMs;
                    notes_.push_back({ What::BackOn, pair.gear, pair.off });
                }
                else if (pair.end == End::GearOff && SameStack(pair.gear, p)) {   // off and on again
                    pair.end = End::None;
                    pair.sinceMs = nowMs;
                    pair.due = false;
                }
            }
            std::erase_if(offs_, [&](const Event& e) { return SameStack(e.piece, p); });
            const auto displaced = offs_;
            std::erase_if(offs_, [&](const Event& e) { return Conflict(e.piece.slots, p.slots); });
            for (const auto& e : displaced) {
                if (Conflict(e.piece.slots, p.slots)) Displaced({ p, skills }, e, nowMs);
            }
            Push(ons_, { p, skills, nowMs });
        }

        /// A piece came off.
        void OnUnequip(const Piece& p, Mask skills, std::int64_t nowMs)
        {
            Prune(nowMs);
            for (auto& pair : pairs_) {
                if (pair.end == End::None && SameStack(pair.gear, p)) {
                    // Kept for kPairMs: what replaces it may be more skill gear.
                    pair.end = End::GearOff;
                    pair.endedMs = nowMs;
                }
            }
            std::erase_if(ons_, [&](const Event& e) { return SameStack(e.piece, p); });
            bool explained = false;
            const auto ons = ons_;
            for (const auto& e : ons) {
                if (!Conflict(e.piece.slots, p.slots)) continue;
                explained = true;
                Displaced(e, { p, skills }, nowMs);
            }
            if (!explained) Push(offs_, { p, skills, nowMs });
        }

        /// Every tick: the skills held (HeldSkills). True when a piece became
        /// due or stopped being due (the page changes).
        bool Tick(Mask held, std::int64_t nowMs)
        {
            Prune(nowMs);
            held_ = held;
            bool changed = false;
            for (auto& pair : pairs_) {
                if (pair.end != End::None) continue;
                // Not within kIdleMs of the swap either: gear put on from a
                // menu, its weapon still to come.
                const bool due = (pair.skills & held) == 0 && nowMs - pair.sinceMs >= kIdleMs;
                changed |= due != pair.due;
                pair.due = due;
                pair.offered |= due;
            }
            return changed;
        }

        /// After an inventory scan: forget what is no longer carried.
        template <class Carried>
        void KeepCarried(Carried&& carried)
        {
            std::erase_if(pairs_, [&](const Pair& pair) {
                if (pair.end != End::None || carried(pair.off)) return false;
                notes_.push_back({ What::Gone, pair.gear, pair.off });
                return true;
            });
        }

        /// Is this the piece to put back, now?
        [[nodiscard]] bool IsDue(std::uint32_t form, std::uint16_t uid) const noexcept
        {
            return std::ranges::any_of(pairs_, [&](const Pair& p) {
                return p.end == End::None && p.due && IsPiece(p.off, form, uid);
            });
        }

        /// Is a press on this piece putting it back, rather than a pick? Also
        /// when it has stopped being due (a key or a wheel entry that still
        /// shows it, the weapon just drawn again), and just after it went on:
        /// Wheeler equips before it says so. Not while it fortifies a skill
        /// held: then it is offered in its own right.
        [[nodiscard]] bool IsUndo(std::uint32_t form, std::uint16_t uid, std::int64_t nowMs) const noexcept
        {
            return std::ranges::any_of(pairs_, [&](const Pair& p) {
                if (!p.offered || (p.offSkills & held_) != 0 || !SameStack(p.off.form, p.off.uid, form, uid)) return false;
                return p.end == End::None || (p.end == End::BackOn && nowMs - p.endedMs <= kPairMs);
            });
        }

        /// Is this a piece some skill gear took off (due or not)?
        [[nodiscard]] bool Remembers(std::uint32_t form, std::uint16_t uid) const noexcept
        {
            return std::ranges::any_of(pairs_, [&](const Pair& p) {
                return p.end == End::None && IsPiece(p.off, form, uid);
            });
        }

        void Clear()
        {
            pairs_.clear();
            ons_.clear();
            offs_.clear();
            notes_.clear();
            held_ = 0;
        }

        /// What happened since the last call, for the log.
        [[nodiscard]] std::vector<Note> TakeNotes() { return std::exchange(notes_, {}); }

    private:
        enum class End : std::uint8_t { None, GearOff, BackOn };
        struct Pair
        {
            Piece gear;
            Mask skills = 0;
            Piece off;
            Mask offSkills = 0;
            std::int64_t sinceMs = 0;   // when the gear went on
            End end = End::None;        // ended pairs stay kPairMs: the swap's other event may be late
            std::int64_t endedMs = 0;
            bool due = false;
            bool offered = false;       // has been due
        };
        struct Event
        {
            Piece piece;
            Mask skills = 0;
            std::int64_t atMs = 0;
        };
        static constexpr std::size_t kMax = 16;

        template <class T>
        static void Push(std::vector<T>& to, T item)
        {
            if (to.size() >= kMax) to.erase(to.begin());
            to.push_back(std::move(item));
        }

        /// `offEvent`'s piece came off because `gearEvent`'s went on.
        void Displaced(const Event& gearEvent, const Event& offEvent, std::int64_t nowMs)
        {
            const Piece& gear = gearEvent.piece;
            const Piece& off = offEvent.piece;
            const Mask skills = gearEvent.skills;
            if (skills == 0 || SameStack(gear, off)) return;
            for (const auto& pair : pairs_) {
                // The put-back itself, or a doubled event: nothing to remember.
                if (SameStack(pair.gear, off) && SameStack(pair.off, gear)) return;
                if (pair.end == End::None && SameStack(pair.gear, gear) && SameStack(pair.off, off)) return;
            }
            bool carried = false;
            for (auto& pair : pairs_) {
                if (pair.end == End::BackOn || !SameStack(pair.gear, off) || !Conflict(pair.off.slots, gear.slots)) continue;
                pair.gear = gear;
                pair.skills = skills;
                pair.sinceMs = nowMs;
                pair.end = End::None;
                pair.due = false;
                notes_.push_back({ What::Remembered, gear, pair.off });
                carried = true;
            }
            if (carried) return;
            const Mask offSkills = offEvent.skills;
            if (offSkills != 0 && (offSkills & ~skills) == 0) return;   // outgrown
            Push(pairs_, Pair{ .gear = gear, .skills = skills, .off = off, .offSkills = offSkills, .sinceMs = nowMs });
            notes_.push_back({ What::Remembered, gear, off });
        }

        void Prune(std::int64_t nowMs)
        {
            const auto old = [nowMs](std::int64_t at) { return nowMs - at > kPairMs; };
            std::erase_if(ons_, [&](const Event& e) { return old(e.atMs); });
            std::erase_if(offs_, [&](const Event& e) { return old(e.atMs); });
            std::erase_if(pairs_, [&](const Pair& p) {
                if (p.end == End::None || !old(p.endedMs)) return false;
                if (p.end == End::GearOff) notes_.push_back({ What::GearOff, p.gear, p.off });
                return true;
            });
        }

        std::vector<Pair> pairs_;
        std::vector<Event> ons_, offs_;   // the last kPairMs
        std::vector<Note> notes_;
        Mask held_ = 0;
    };
}
