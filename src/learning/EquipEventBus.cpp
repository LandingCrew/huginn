#include "EquipEventBus.h"
#include "state/StateManager.h"
#include "state/StateEvaluator.h"
#include "Globals.h"

#include <algorithm>
#include <spdlog/spdlog.h>

namespace Huginn::Learning
{
    void EquipEventBus::Subscribe(IEquipSubscriber* subscriber)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_subscribers.push_back(subscriber);
    }

    void EquipEventBus::Dispatch(const EquipEvent& event)
    {
        // Snapshot subscriber list under m_mutex, then dispatch OUTSIDE it.
        // Subscribers acquire their own internal locks (the choice learner's m_mutex),
        // so dispatching under m_mutex would create a lock-inversion risk if any code path
        // ever holds those locks and calls Dispatch() or Subscribe().
        std::vector<IEquipSubscriber*> snapshot;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            snapshot = m_subscribers;
        }

        for (auto* subscriber : snapshot) {
            subscriber->OnEquipEvent(event);
        }
    }

    void EquipEventBus::Tick(std::chrono::steady_clock::time_point now)
    {
        std::vector<IEquipSubscriber*> snapshot;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            snapshot = m_subscribers;
        }
        for (auto* subscriber : snapshot) {
            subscriber->OnTick(now);
        }
    }

    void EquipEventBus::Reset()
    {
        std::vector<IEquipSubscriber*> snapshot;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            snapshot = m_subscribers;
        }
        for (auto* subscriber : snapshot) {
            subscriber->OnReset();
        }
    }

    EquipEvent EquipEventBus::Capture(RE::FormID formID, EquipSource source)
    {
        EquipEvent event;
        event.formID = formID;
        event.source = source;

        // Evaluate state once for all subscribers: the discretized GameState
        // ([Reach] reads whether the press was in a fight). 0.24.57: the old
        // learner's press-time features (StateFeatures) retired with it.
        auto& stateMgr = State::StateManager::GetSingleton();
        auto player = stateMgr.GetPlayerState();
        auto targets = stateMgr.GetTargets();

        if (auto* evaluator = Huginn::GetStateEvaluator()) {
            event.gameState = evaluator->EvaluateCurrentState(player, targets);
        }

        return event;
    }

}  // namespace Huginn::Learning
