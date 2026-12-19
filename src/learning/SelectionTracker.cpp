#include "SelectionTracker.h"
#include "EquipEventBus.h"
#include "SelectionLog.h"
#include "SelectionLogV3.h"
#include "ReachReporter.h"
#include "Config.h"
#include "Globals.h"
#include "state/StateManager.h"
#include "telemetry/SoakMetrics.h"

namespace Huginn::Learning
{
    namespace
    {
        std::string FormName(RE::FormID formID)
        {
            const auto* form = RE::TESForm::LookupByID(formID);
            const char* name = form ? form->GetName() : nullptr;
            return (name && *name) ? name : "?";
        }

        float MsSince(std::chrono::steady_clock::time_point then,
                      std::chrono::steady_clock::time_point now)
        {
            return std::chrono::duration<float, std::milli>(now - then).count();
        }
    }

    SelectionKind SelectionTracker::KindOf(RE::FormID formID)
    {
        // Used up rather than worn. A scroll is NOT here: selecting one puts it
        // in a hand, and the equip is the selection -- casting it later is not
        // a second one. (A cast inside the window still confirms it; see
        // OnConsumed.)
        if (const auto* form = RE::TESForm::LookupByID(formID)) {
            switch (form->GetFormType()) {
            case RE::FormType::AlchemyItem:
            case RE::FormType::SoulGem:
                return SelectionKind::Consumable;
            default:
                break;
            }
        }
        return SelectionKind::Equip;
    }

    bool SelectionTracker::IsStillEquipped(RE::FormID formID)
    {
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player || formID == 0) return false;

        // Hands: weapons, spells, scrolls, the torch.
        for (const bool left : { false, true }) {
            if (const auto* obj = player->GetEquippedObject(left); obj && obj->GetFormID() == formID) {
                return true;
            }
        }

        // Selecting "Unarmed" empties the hand rather than putting a form in it,
        // so the hand reads as nothing at all (LoreRim 2026-10-02: FE62CA7F never
        // confirmed). An empty right hand is that selection still standing.
        if (const auto* weap = RE::TESForm::LookupByID<RE::TESObjectWEAP>(formID);
            weap && weap->IsHandToHandMelee() && !player->GetEquippedObject(false)) {
            return true;
        }
        if (const auto* ammo = player->GetCurrentAmmo(); ammo && ammo->GetFormID() == formID) {
            return true;
        }
        if (const auto* form = RE::TESForm::LookupByID(formID); form && form->Is(RE::FormType::Armor)) {
            return player->GetWornArmor(formID) != nullptr;
        }
        return false;
    }

    std::int64_t SelectionTracker::SteadyMs(std::chrono::steady_clock::time_point t)
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count();
    }

    void SelectionTracker::LogPending(const EquipEvent& event)
    {
        logger::info("[Selection] Pending {:08X} '{}' src={} via={} kind={}{}{}"sv,
            event.formID, FormName(event.formID), EquipSourceToString(event.source), event.via,
            SelectionKindToString(event.kind),
            event.attribution.empty() ? ""sv : " case="sv, event.attribution);
    }

    bool SelectionTracker::Select(RE::FormID formID, EquipSource source, std::string via,
                                  std::string attribution)
    {
        if (formID == 0) return false;

        // R4: a pick of this item the v3 log was keeping on its own (one the
        // learner skipped, made a moment earlier) is this same selection.
        SelectionLogV3::OnTrackerSelect(formID);

        // One record per item: a second event for an item already pending is
        // the same selection (both hands, a doubled TESEquipEvent, the equip
        // event that follows a Huginn key press...).
        //
        // One upgrade: an outside selection followed by a Huginn one for the
        // same item is a Huginn pick whose equip event arrived first (Wheeler
        // may equip before it calls back). Huginn's label wins, and the outside
        // attribution is dropped so it never reaches accept%. Inside the hold
        // (WheelAttributionHold, 0.23.39) the outside pick was never announced,
        // so the one Pending line written is Huginn's; after it, the late
        // relabel is logged as before.
        {
            std::optional<Pending> confirmNow;
            bool known = false;
            {
                std::lock_guard lock(m_mutex);
                for (auto it = m_pending.begin(); it != m_pending.end(); ++it) {
                    Pending& p = *it;
                    if (p.event.formID != formID) continue;
                    known = true;
                    if (p.event.source == EquipSource::External && source != EquipSource::External) {
                        const bool wasHeld = p.hold.Held();
                        const auto action = p.hold.OnHuginnSelect();
                        if (!wasHeld) {
                            logger::info("[Selection] {:08X} pending as External ({}) is a {} pick -- relabelled"sv,
                                formID, p.event.via, EquipSourceToString(source));
                        } else {
                            logger::debug("[Selection] {:08X} equip event came {:.0f}ms ahead of its {} pick -- one selection"sv,
                                formID, MsSince(p.selectedAt, std::chrono::steady_clock::now()),
                                EquipSourceToString(source));
                        }
                        p.event.source = source;
                        p.event.via = std::move(via);
                        p.event.attribution.clear();
                        if (action == Core::WheelAttributionHold::Action::Announce ||
                            action == Core::WheelAttributionHold::Action::AnnounceConfirm) {
                            LogPending(p.event);
                        }
                        if (action == Core::WheelAttributionHold::Action::AnnounceConfirm) {
                            // Its count dropped during the hold: confirm now, outside the lock.
                            confirmNow = std::move(p);
                            m_pending.erase(it);
                        }
                    } else {
                        logger::debug("[Selection] {:08X} already pending ({} via {}) -- same selection"sv,
                            formID, EquipSourceToString(p.event.source), p.event.via);
                    }
                    break;
                }
            }
            if (confirmNow) {
                Confirm(confirmNow->event, confirmNow->selectedAt, "consumed");
            }
            if (known) return false;
        }

        // Capture OUTSIDE m_mutex: it takes StateManager and cache locks.
        const auto now = std::chrono::steady_clock::now();
        EquipEvent event = EquipEventBus::Capture(formID, source);
        event.kind = KindOf(formID);
        event.via = std::move(via);
        event.attribution = std::move(attribution);
        if (!event.attribution.empty() && event.attribution[0] == 'A') {
            event.notCandidate = PipelineStateCache::GetSingleton().NotCandidateReason(formID);
        }
        event.shown = PipelineStateCache::GetSingleton().TakeSnapshot();
        event.loadGeneration = g_loadGeneration.load(std::memory_order_relaxed);
        // R4: the selection log v3's context for this press (logging only).
        event.v3 = SelectionLogV3::CaptureForPress(formID, source, event.via);

        const float windowMs = event.kind == SelectionKind::Consumable
            ? Config::CONSUMPTION_HUGINN_WINDOW_MS
            : Config::SELECTION_CONFIRM_MS;
        const auto deadline = now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<float, std::milli>(windowMs));

        // 0.24.73: a poison picked counts as the weapon's coat until the game
        // puts it on (core/WeaponCoat.h EffectiveCoat): the other poisons stay
        // off the keys in between.
        if (event.kind == SelectionKind::Consumable && source != EquipSource::External) {
            if (const auto* form = RE::TESForm::LookupByID(formID)) {
                if (const auto* alch = form->As<RE::AlchemyItem>(); alch && alch->IsPoison()) {
                    State::StateManager::GetSingleton().NotePoisonPicked(formID);
                }
            }
        }

        // A soul gem is used up the moment Huginn's key succeeds -- and only a
        // Huginn key can select one, which calls back on success alone. A
        // reusable gem (Azura's Star, the Black Star) is emptied rather than
        // removed, so its count never drops and the count-drop confirmation
        // could never fire. Confirm at once instead.
        if (const auto* form = RE::TESForm::LookupByID(formID); form && form->Is(RE::FormType::SoulGem)) {
            logger::info("[Selection] {:08X} '{}' src={} via={} -- soul gem used, confirmed at once"sv,
                formID, FormName(formID), EquipSourceToString(source), event.via);
            Confirm(event, now, "used");
            return false;   // nothing left pending
        }

        Pending pending{ std::move(event), now, deadline, {} };
        if (pending.hold.Begin(SteadyMs(now), source == EquipSource::External, pending.event.via) ==
            Core::WheelAttributionHold::Action::Announce) {
            LogPending(pending.event);
        } else {
            logger::debug("[Selection] Holding {:08X} '{}' (External via {}) up to {}ms for Huginn's wheel callback"sv,
                formID, FormName(formID), pending.event.via, Core::WheelAttributionHold::HOLD_MS);
        }

        std::lock_guard lock(m_mutex);
        for (const auto& p : m_pending) {
            if (p.event.formID == formID) return false;  // lost a race to an identical select
        }
        m_pending.push_back(std::move(pending));
        return true;
    }

    bool SelectionTracker::GateHold(RE::FormID formID)
    {
        if (formID == 0) return false;
        std::lock_guard lock(m_mutex);
        for (auto& p : m_pending) {
            if (p.event.formID == formID) {
                p.gate.Hold();
                return true;
            }
        }
        return false;
    }

    void SelectionTracker::GateRelease(RE::FormID formID, bool retime)
    {
        if (formID == 0) return;
        const auto now = std::chrono::steady_clock::now();
        std::lock_guard lock(m_mutex);
        for (auto& p : m_pending) {
            if (p.event.formID != formID) continue;
            if (p.gate.Release() && retime) {
                // The confirm window from the equip, not the press (core/SelectionGate.h).
                const float windowMs = p.event.kind == SelectionKind::Consumable
                    ? Config::CONSUMPTION_HUGINN_WINDOW_MS
                    : Config::SELECTION_CONFIRM_MS;
                // Both on a clock that starts now: the act is 0.
                const double leftMs = std::chrono::duration<double, std::milli>(p.deadline - now).count();
                const double deadlineMs = Core::SelectionGate::RetimedDeadline(leftMs, 0.0, windowMs);
                p.deadline = now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<double, std::milli>(deadlineMs));
                logger::debug("[Selection] {:08X} '{}': its equip went through the hand equip gate; confirm window "
                              "restarts ({:.0f}ms from now)"sv,
                    formID, FormName(formID), deadlineMs);
            }
            return;
        }
    }

    bool SelectionTracker::OnConsumed(RE::FormID formID)
    {
        std::optional<Pending> hit;
        {
            std::lock_guard lock(m_mutex);
            for (auto it = m_pending.begin(); it != m_pending.end(); ++it) {
                if (it->event.formID == formID) {
                    // Its equip still parked at the hand equip gate: this drop
                    // is not the press's (the other hand casting the same
                    // scroll). Nothing is decided until the gate lets go.
                    if (it->gate.Held()) {
                        return true;
                    }
                    // Held (it may yet be Huginn's wheel): the drop is kept and
                    // confirms when the hold resolves, under the right label.
                    if (it->hold.OnConsumed() == Core::WheelAttributionHold::Action::Defer) {
                        return true;
                    }
                    hit = std::move(*it);
                    m_pending.erase(it);
                    break;
                }
            }
        }
        if (!hit) return false;

        Confirm(hit->event, hit->selectedAt, "consumed");
        return true;
    }

    void SelectionTracker::Update()
    {
        const auto now = std::chrono::steady_clock::now();
        // Deferred subscriber work (the learner's passed-over updates) runs on
        // this tick whether or not anything is pending here.
        EquipEventBus::GetSingleton().Tick(now);

        std::vector<Pending> due;
        std::vector<Pending> consumed;   // held picks whose count dropped during the hold
        {
            std::lock_guard lock(m_mutex);
            if (m_pending.empty()) return;
            const auto nowMs = SteadyMs(now);
            for (auto it = m_pending.begin(); it != m_pending.end();) {
                // A held pick whose window ran out without Huginn's callback:
                // the player's own wheel. Announced now as the outside pick it is.
                const auto action = it->hold.Tick(nowMs);
                if (action == Core::WheelAttributionHold::Action::Announce ||
                    action == Core::WheelAttributionHold::Action::AnnounceConfirm) {
                    LogPending(it->event);
                }
                if (action == Core::WheelAttributionHold::Action::AnnounceConfirm) {
                    consumed.push_back(std::move(*it));
                    it = m_pending.erase(it);
                    continue;
                }
                // Its equip parked at the hand equip gate: not decided yet
                // (core/SelectionGate.h); the deadline restarts when it goes.
                if (it->gate.Held()) {
                    ++it;
                    continue;
                }
                if (!it->hold.Held() && now >= it->deadline) {
                    due.push_back(std::move(*it));
                    it = m_pending.erase(it);
                } else {
                    ++it;
                }
            }
        }

        for (auto& p : consumed) {
            Confirm(p.event, p.selectedAt, "consumed");
        }
        for (auto& p : due) {
            if (p.event.kind == SelectionKind::Equip && IsStillEquipped(p.event.formID)) {
                Confirm(p.event, p.selectedAt, "still equipped");
                continue;
            }
            // A transition the player caused, and rare -- info, not debug.
            logger::info("[Selection] Not confirmed {:08X} '{}' src={} after {:.0f}ms -- {}"sv,
                p.event.formID, FormName(p.event.formID), EquipSourceToString(p.event.source),
                MsSince(p.selectedAt, now),
                p.event.kind == SelectionKind::Consumable ? "count never dropped"sv
                                                          : "no longer equipped"sv);
        }
    }

    void SelectionTracker::Withdraw(RE::FormID formID, std::string_view why)
    {
        SelectionLogV3::OnTrackerSelect(formID);   // R4: an undo is not a v3-only pick either
        std::lock_guard lock(m_mutex);
        for (auto it = m_pending.begin(); it != m_pending.end(); ++it) {
            if (it->event.formID == formID) {
                // Only Huginn's own paths withdraw, so a held outside pick here
                // is a Huginn pick whose equip event came first; it was never
                // announced, and is not now.
                logger::info("[Selection] Withdrawn {:08X} '{}' src={}{} -- {}"sv,
                    formID, FormName(formID), EquipSourceToString(it->event.source),
                    it->hold.Held() ? " (held: its equip event came ahead of the pick)"sv : ""sv, why);
                m_pending.erase(it);
                return;
            }
        }
    }

    void SelectionTracker::Clear()
    {
        {
            std::lock_guard lock(m_mutex);
            if (!m_pending.empty()) {
                logger::info("[Selection] Cleared {} pending selection(s) unconfirmed (reset)"sv, m_pending.size());
            }
            m_pending.clear();
            m_lastEquipPick.clear();   // a repeat across a load or a reset is a new decision
        }
        EquipEventBus::GetSingleton().Reset();
        ReachReporter::Reset();   // the gear repeat window
    }

    void SelectionTracker::ForgetRepeats()
    {
        std::lock_guard lock(m_mutex);
        m_lastEquipPick.clear();
    }

    void SelectionTracker::Confirm(EquipEvent& event, std::chrono::steady_clock::time_point selectedAt,
                                   const char* how)
    {
        const auto confirmedAt = std::chrono::steady_clock::now();
        event.confirmMs = MsSince(selectedAt, confirmedAt);

        // One decision, one reward: the same item EQUIPPED again inside the
        // window is the same decision (Config::REPEAT_PICK_WINDOW_SEC). Decided
        // here, once, so the learner and the recency memory agree; the window
        // slides, so toggling back and forth never re-earns it.
        if (event.kind == SelectionKind::Equip) {
            std::lock_guard lock(m_mutex);
            auto [it, fresh] = m_lastEquipPick.try_emplace(event.formID, confirmedAt);
            if (!fresh) {
                event.repeatPick = std::chrono::duration<float>(confirmedAt - it->second).count()
                                   < Config::REPEAT_PICK_WINDOW_SEC;
                it->second = confirmedAt;
            }
        }

        // Soak telemetry: an outside selection's A-E case, counted once it is
        // real. Counted here, not when the equip event arrived, so a Huginn pick
        // relabelled above, or a pick that never confirmed, stays out of accept%.
        if (event.source == EquipSource::External && !event.attribution.empty()) {
            Telemetry::SoakMetrics::GetSingleton().RecordEquipCase(event.attribution[0]);
            // The [Reach] line and the heartbeat's reach split: one per reach-in,
            // counted exactly where reachIns is (0.23.39; logging only).
            ReachReporter::OnSelectionReach(event);
        }

        // Log BEFORE dispatch. R8.2: the logged decision rides on the event to
        // the ChoiceSubscriber (the learner's choice set is the log's).
        SelectionLog::LogConfirmed(event, how);
        event.v3Decision = SelectionLogV3::OnConfirmed(event, selectedAt, how);
        EquipEventBus::GetSingleton().Dispatch(event);
    }
}
