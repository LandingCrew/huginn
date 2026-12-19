#include "IntuitionMenu.h"

#include "IntuitionSettings.h"
#include "HudVisibilityManager.h"
#include "slot/SlotAssignment.h"
#include "candidate/CandidateTypes.h"
#include "state/PlayerActorState.h"
#include "weapon/WeaponData.h"
#include "slot/SlotAllocator.h"
#include "wheeler/WheelerClient.h"
#include "core/EffectColumns.h"   // Verbose: the explanation's column name (R8.4)
#include "core/NeedIds.h"         // ... and need name

#include <algorithm>
#include <atomic>
#include <format>

namespace Huginn::UI
{
    // ─── Lifecycle ───────────────────────────────────────────

    void IntuitionMenu::Register()
    {
        auto* ui = RE::UI::GetSingleton();
        if (ui) {
            ui->Register(MENU_NAME, CreateInstance);
            logger::info("IntuitionMenu registered"sv);
        }
    }

    RE::IMenu* IntuitionMenu::CreateInstance()
    {
        return new IntuitionMenu();
    }

    namespace
    {
        // When Show() last queued a kShow that RE::UI has not acted on yet;
        // 0 = none pending. See Show().
        std::atomic<std::int64_t> g_showQueuedMs{ 0 };
        // A kShow the UI never answers must not block re-showing for good.
        constexpr std::int64_t SHOW_PENDING_MAX_MS = 2000;

        std::int64_t NowMs() noexcept
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        // The kShow last reported as unanswered (its g_showQueuedMs value),
        // so each one is reported once, from the tick or from Show().
        std::atomic<std::int64_t> g_showReportedMs{ 0 };
        // kShows in a row that RE::UI never answered; reset when it opens us.
        std::atomic<int> g_showsUnanswered{ 0 };

        // What RE::UI holds for IntuitionMenu, for a kShow it never answered
        // (2026-10-11 08:05: every kShow after a door went unanswered for the
        // rest of the session; inventory still opened, compass still drew).
        // Tells "UI believes we are still on the stack" (kShow is a no-op)
        // from "the message never ran". Main thread only: menuStack and
        // menuMap are mutated there, so this runs as a UI task.
        void DumpUiState(int a_unanswered)
        {
            auto* ui = RE::UI::GetSingleton();
            if (!ui) return;

            auto nameOf = [ui](const RE::IMenu* a_menu) -> std::string {
                for (const auto& [name, entry] : ui->menuMap) {
                    if (entry.menu.get() == a_menu) return std::string(name.c_str());
                }
                return "?";
            };

            const auto* self = IntuitionMenu::GetSingleton();
            const auto it = ui->menuMap.find(RE::BSFixedString(IntuitionMenu::MENU_NAME));
            const bool unregistered = it == ui->menuMap.end();
            if (unregistered) {
                logger::warn("[Intuition] UI dump (#{}): IntuitionMenu not in menuMap"sv, a_unanswered);
            } else {
                const RE::IMenu* entryMenu = it->second.menu.get();
                logger::warn("[Intuition] UI dump (#{}): menuMap entry menu={} (singleton {}) create={} flags=0x{:X} onStack={}"sv,
                    a_unanswered, entryMenu ? "set" : "null",
                    entryMenu == self ? "same" : "differs",
                    it->second.create == &IntuitionMenu::CreateInstance ? "ours" : "other",
                    entryMenu ? entryMenu->menuFlags.underlying() : 0u,
                    entryMenu ? entryMenu->OnStack() : false);
            }

            std::string stack;
            int selfIndex = -1;
            for (std::uint32_t i = 0; i < ui->menuStack.size(); ++i) {
                const RE::IMenu* menu = ui->menuStack[i].get();
                if (menu && menu == self) selfIndex = static_cast<int>(i);
                stack += std::format("{}{}", i ? ", " : "", menu ? nameOf(menu) : "null");
            }
            logger::warn("[Intuition] UI dump (#{}): IntuitionMenu {} | stack[{}]: {}"sv,
                a_unanswered,
                selfIndex >= 0 ? std::format("on stack at {}", selfIndex) : "not on stack",
                ui->menuStack.size(), stack);
            logger::warn("[Intuition] UI dump (#{}): menuSystemVisible={} closingAllMenus={} pauseCount={} modal={}"sv,
                a_unanswered, ui->menuSystemVisible, ui->closingAllMenus,
                ui->numPausesGame, ui->modal);

            // 2026-11-01 11:06: after a load door the menu's entry was gone
            // from menuMap (first dump of this fault; every later kShow,
            // the dMenu reset's included, was dropped, since RE::UI ignores
            // a kShow for a name it does not know). Who removed it is not
            // known. Put the entry back and queue a fresh kShow; this runs
            // on the main thread, where menuMap is mutated.
            //
            // Only with no instance left anywhere (none on the stack, the
            // singleton cleared by the destructor): the new entry starts
            // with no menu, so a kShow builds a fresh instance, and an old
            // one still drawing would end up beside it with no entry to hide
            // it through. At most kMaxReRegisters per session: if whatever
            // removes the entry keeps doing it, the warnings stop instead of
            // repeating every 2 s, and the dumps go on saying so.
            static int s_reRegisters = 0;
            constexpr int kMaxReRegisters = 3;
            if (unregistered && selfIndex < 0 && self == nullptr) {
                if (s_reRegisters >= kMaxReRegisters) {
                    if (s_reRegisters++ == kMaxReRegisters) {
                        logger::warn("[Intuition] Not re-registering IntuitionMenu again: the entry went missing {} times this session"sv,
                            kMaxReRegisters + 1);
                    }
                    return;
                }
                ++s_reRegisters;
                ui->Register(IntuitionMenu::MENU_NAME, &IntuitionMenu::CreateInstance);
                const bool back = ui->menuMap.find(RE::BSFixedString(IntuitionMenu::MENU_NAME)) != ui->menuMap.end();
                logger::warn("[Intuition] Re-registered IntuitionMenu with RE::UI ({}, {} of {} this session); showing again"sv,
                    back ? "entry back" : "STILL MISSING", s_reRegisters, kMaxReRegisters);
                if (back) {
                    g_showQueuedMs.store(0, std::memory_order_release);
                    IntuitionMenu::Show();
                }
            } else if (unregistered) {
                logger::warn("[Intuition] Not re-registering IntuitionMenu: an instance still exists ({})"sv,
                    selfIndex >= 0 ? "on the stack" : "the singleton is set");
            }
        }

        // One warning per unanswered kShow (queued at a_queuedAt), plus the
        // UI dump. Called from the tick, and from Show() for the case the tick
        // missed (it is suspended through a load screen).
        void ReportUnansweredShow(std::int64_t a_queuedAt, std::int64_t a_now)
        {
            if (g_showReportedMs.exchange(a_queuedAt, std::memory_order_acq_rel) == a_queuedAt) return;
            const int unanswered = g_showsUnanswered.fetch_add(1, std::memory_order_acq_rel) + 1;
            logger::warn("[Intuition] kShow queued {} ms ago never answered by RE::UI ({} in a row)"sv,
                a_now - a_queuedAt, unanswered);
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddUITask([unanswered]() { DumpUiState(unanswered); });
            }
        }
    }

    void IntuitionMenu::OnMenuOpenClose(bool a_opening) noexcept
    {
        logger::info("IntuitionMenu {} by RE::UI"sv, a_opening ? "opened" : "closed");
        g_showQueuedMs.store(0, std::memory_order_release);
        if (a_opening) {
            const int unanswered = g_showsUnanswered.exchange(0, std::memory_order_acq_rel);
            if (unanswered > 0) {
                logger::info("[Intuition] opened after {} unanswered kShow(s)"sv, unanswered);
            }
        }
    }

    void IntuitionMenu::CheckPendingShow()
    {
        const std::int64_t queuedAt = g_showQueuedMs.load(std::memory_order_acquire);
        if (queuedAt == 0) return;
        const std::int64_t now = NowMs();
        if (now - queuedAt >= SHOW_PENDING_MAX_MS) {
            ReportUnansweredShow(queuedAt, now);
        }
    }

    void IntuitionMenu::Show()
    {
        if (!IntuitionSettings::GetSingleton().IsEnabled()) {
            logger::info("IntuitionMenu::Show() - disabled via INI, skipping"sv);
            return;
        }

        auto* ui = RE::UI::GetSingleton();
        if (!ui) {
            logger::warn("IntuitionMenu::Show() - RE::UI is null"sv);
            return;
        }

        bool alreadyOpen = ui->IsMenuOpen(MENU_NAME);
        auto* singleton = GetSingleton();
        logger::info("IntuitionMenu::Show() - alreadyOpen={}, singleton={}"sv,
            alreadyOpen, singleton != nullptr);

        if (!alreadyOpen) {
            // One kShow at a time. IsMenuOpen stays false until the UI thread
            // processes the queued message, so two LoadingMenu closes 124 ms
            // apart queued two (2026-09-30 21:36:23, entering a cave), and
            // the widget never drew again -- not even through the hotkey.
            const std::int64_t queuedAt = g_showQueuedMs.load(std::memory_order_acquire);
            if (queuedAt != 0 && NowMs() - queuedAt < SHOW_PENDING_MAX_MS) {
                logger::info("IntuitionMenu::Show() - kShow already queued {} ms ago, skipping"sv,
                    NowMs() - queuedAt);
                return;
            }
            if (queuedAt != 0) {
                ReportUnansweredShow(queuedAt, NowMs());
            }
            auto* msgQueue = RE::UIMessageQueue::GetSingleton();
            if (msgQueue) {
                g_showQueuedMs.store(NowMs(), std::memory_order_release);
                msgQueue->AddMessage(MENU_NAME, RE::UI_MESSAGE_TYPE::kShow, nullptr);
                logger::info("IntuitionMenu::Show() - kShow message queued"sv);
                // Reopened (load, cell change): full re-push on the next run.
                RequestResync();
                Slot::SlotAllocator::GetSingleton().MarkPageDirty();
            } else {
                logger::warn("IntuitionMenu::Show() - UIMessageQueue is null"sv);
            }
        }
    }

    void IntuitionMenu::Hide()
    {
        auto* ui = RE::UI::GetSingleton();
        if (ui && ui->IsMenuOpen(MENU_NAME)) {
            auto* msgQueue = RE::UIMessageQueue::GetSingleton();
            if (msgQueue) {
                msgQueue->AddMessage(MENU_NAME, RE::UI_MESSAGE_TYPE::kHide, nullptr);
                logger::info("IntuitionMenu::Hide() - kHide message queued"sv);
            }
        } else {
            logger::debug("IntuitionMenu::Hide() - not open or UI null"sv);
        }
    }

    IntuitionMenu* IntuitionMenu::GetSingleton()
    {
        // Stage 3a: Thread-safe singleton access
        return s_instance.load(std::memory_order_acquire);
    }

    // ─── Constructor ─────────────────────────────────────────

    IntuitionMenu::IntuitionMenu()
    {
        logger::info("IntuitionMenu::IntuitionMenu() - constructor called (previous singleton={})"sv,
            s_instance.load(std::memory_order_acquire) != nullptr);

        // HUD-style flags: always visible, updated each frame, doesn't block saving
        auto& flags = menuFlags;
        flags.set(RE::UI_MENU_FLAGS::kAlwaysOpen);
        flags.set(RE::UI_MENU_FLAGS::kRequiresUpdate);
        flags.set(RE::UI_MENU_FLAGS::kAllowSaving);

        depthPriority = 0;

        // Stage 3a: Thread-safe singleton initialization
        // Set singleton BEFORE any deferred calls (SetPosition, SetWidgetAlpha)
        // so that AddUITask lambdas can find us via GetSingleton().
        s_instance.store(this, std::memory_order_release);

        // Load the SWF — BSScaleformManager prepends "Data/Interface/" and appends ".swf"
        auto* scaleformManager = RE::BSScaleformManager::GetSingleton();
        if (scaleformManager && scaleformManager->LoadMovie(this, uiMovie, FILE_NAME.data())) {
            logger::info("IntuitionMenu SWF loaded"sv);

            // No mouse cursor — this is a passive HUD element
            uiMovie->SetMouseCursorCount(0);

            // Grab the widget instance placed at _root.widget in the SWF
            uiMovie->GetVariable(&m_widget, "_root.widget");

            if (m_widget.IsObject()) {
                logger::info("IntuitionMenu: _root.widget found (type={})"sv,
                    static_cast<int>(m_widget.GetType()));
                // A fresh SWF starts with empty slots, and the backend's
                // identical-frame cache still holds the previous instance's
                // bar. Request the resync HERE: requested only in Show(), it
                // could be consumed by a push to the old, closing instance
                // before this one existed (/code-review #148).
                RequestResync();
                Slot::SlotAllocator::GetSingleton().MarkPageDirty();
            } else {
                logger::error("IntuitionMenu: _root.widget not found (type={})"sv,
                    static_cast<int>(m_widget.GetType()));
            }

            // Log viewport info
            RE::GViewport viewport;
            uiMovie->GetViewport(&viewport);
            logger::info("IntuitionMenu viewport: {}x{} at ({},{}) buf={}x{}"sv,
                viewport.width, viewport.height, viewport.left, viewport.top,
                viewport.bufferWidth, viewport.bufferHeight);

            auto scaleMode = uiMovie->GetViewScaleMode();
            logger::info("IntuitionMenu scaleMode={}"sv, static_cast<int>(scaleMode));

            // Apply position and scale from INI settings
            const auto& settings = IntuitionSettings::GetSingleton();
            SetPosition(settings.GetPositionX(), settings.GetPositionY());
            SetWidgetAlpha(settings.GetAlpha());

            // Apply user-configurable scale via AS2 _xscale/_yscale (percentage-based)
            float scalePct = settings.GetScale();
            RE::GFxValue root;
            uiMovie->GetVariable(&root, "_root");
            if (root.IsObject()) {
                root.SetMember("_xscale", static_cast<double>(scalePct));
                root.SetMember("_yscale", static_cast<double>(scalePct));
                logger::info("IntuitionMenu: scale set to {}%"sv, scalePct);
            }

            // Push INI toggles to AS2 widget
            if (m_widget.IsObject()) {
                RE::GFxValue caArg{ static_cast<double>(settings.GetChildAlpha()) };
                m_widget.Invoke("setChildAlpha", nullptr, &caArg, 1);

                RE::GFxValue seArg{ static_cast<double>(static_cast<int>(settings.GetSlotEffect())) };
                m_widget.Invoke("setSlotEffect", nullptr, &seArg, 1);
            }
        } else {
            logger::error("IntuitionMenu: failed to load {}.swf"sv, FILE_NAME);
        }
    }

    // ─── IMenu Overrides ─────────────────────────────────────

    void IntuitionMenu::AdvanceMovie(float a_interval, [[maybe_unused]] std::uint32_t a_currentTime)
    {
        if (uiMovie) {
            uiMovie->Advance(a_interval);
        }
        // Drive animation tick from C++ — Scaleform GFx in Skyrim does not
        // reliably fire AS2 onEnterFrame, so we call tick() directly every
        // render frame with the actual delta time from the game engine.
        if (m_widget.IsObject()) {
            RE::GFxValue arg{ static_cast<double>(a_interval) };
            m_widget.Invoke("tick", nullptr, &arg, 1);
        }
        FollowHudAlpha(a_interval);
    }

    // ─── Public API ──────────────────────────────────────────
    // THREAD SAFETY: All public API methods defer GFx work to the UI thread
    // via SKSE::GetTaskInterface()->AddUITask().  The update handler calls
    // these from its own thread; Scaleform's GFx runtime is NOT thread-safe,
    // so direct cross-thread Invoke / CreateString / SetMember would race
    // with the render thread.  String parameters are copied into the lambda
    // capture so the backing storage outlives the caller's scope.

    void IntuitionMenu::SetSlot(int index, std::string_view name,
        IntuitionSlotType type, double confidence, std::string_view detail,
        Slot::SlotVisualState visualState)
    {
        auto* tasks = SKSE::GetTaskInterface();
        if (!tasks) return;

        tasks->AddUITask(
            [index, name = std::string(name), type, confidence,
             detail = std::string(detail), visualState]() {
                auto* self = GetSingleton();
                if (!self || !self->m_widget.IsObject() || !self->uiMovie) return;

                // CreateString copies into the movie's managed heap so the AS2 VM
                // can safely reference the data across frames.
                std::array<RE::GFxValue, 6> args;  // One more argument
                args[0] = static_cast<double>(index);
                self->uiMovie->CreateString(&args[1], name.c_str());
                args[2] = static_cast<double>(static_cast<int>(type));
                args[3] = confidence;
                self->uiMovie->CreateString(&args[4], detail.c_str());
                args[5] = static_cast<double>(static_cast<int>(visualState));  // NEW

                self->m_widget.Invoke("setSlot", nullptr, args.data(), args.size());
            });
    }

    void IntuitionMenu::SetSlotCount(int count)
    {
        auto* tasks = SKSE::GetTaskInterface();
        if (!tasks) return;

        tasks->AddUITask([count]() {
            auto* self = GetSingleton();
            if (!self || !self->m_widget.IsObject()) return;

            RE::GFxValue arg{ static_cast<double>(count) };
            self->m_widget.Invoke("setSlotCount", nullptr, &arg, 1);
        });
    }

    void IntuitionMenu::SetPage(int current, int total, std::string_view name)
    {
        auto* tasks = SKSE::GetTaskInterface();
        if (!tasks) return;

        tasks->AddUITask([current, total, name = std::string(name)]() {
            auto* self = GetSingleton();
            if (!self || !self->m_widget.IsObject() || !self->uiMovie) return;

            std::array<RE::GFxValue, 3> args;
            args[0] = static_cast<double>(current);
            args[1] = static_cast<double>(total);
            self->uiMovie->CreateString(&args[2], name.c_str());

            self->m_widget.Invoke("setPage", nullptr, args.data(), args.size());
        });
    }

    void IntuitionMenu::SetWidgetAlpha(double alpha)
    {
        auto* tasks = SKSE::GetTaskInterface();
        if (!tasks) return;

        tasks->AddUITask([alpha]() {
            auto* self = GetSingleton();
            if (!self || !self->m_widget.IsObject()) return;

            RE::GFxValue arg{ alpha };
            self->m_widget.Invoke("setWidgetAlpha", nullptr, &arg, 1);
        });
    }

    void IntuitionMenu::SetPosition(float percentX, float percentY)
    {
        auto* tasks = SKSE::GetTaskInterface();
        if (!tasks) return;

        tasks->AddUITask([percentX, percentY]() {
            auto* self = GetSingleton();
            if (!self || !self->uiMovie) return;

            RE::GViewport viewport;
            self->uiMovie->GetViewport(&viewport);

            const float scaleX = static_cast<float>(viewport.width)  / IntuitionDefaults::STAGE_WIDTH;
            const float scaleY = static_cast<float>(viewport.height) / IntuitionDefaults::STAGE_HEIGHT;
            const float scale  = std::min(scaleX, scaleY);

            const float renderedW = IntuitionDefaults::STAGE_WIDTH  * scale;
            const float renderedH = IntuitionDefaults::STAGE_HEIGHT * scale;
            const float offsetX   = (static_cast<float>(viewport.width)  - renderedW) / 2.0f;
            const float offsetY   = (static_cast<float>(viewport.height) - renderedH) / 2.0f;

            const float screenX = static_cast<float>(viewport.width)  * percentX / 100.0f;
            const float screenY = static_cast<float>(viewport.height) * percentY / 100.0f;
            const float stageX  = (screenX - offsetX) / scale;
            const float stageY  = (screenY - offsetY) / scale;

            RE::GFxValue root;
            self->uiMovie->GetVariable(&root, "_root");
            if (root.IsObject()) {
                root.SetMember("_x", static_cast<double>(stageX));
                root.SetMember("_y", static_cast<double>(stageY));
                logger::info("IntuitionMenu: position {}%,{}% -> stage ({:.1f}, {:.1f}) [viewport {}x{}, scale {:.2f}, offset ({:.0f},{:.0f})]"sv,
                    percentX, percentY, stageX, stageY,
                    viewport.width, viewport.height, scale, offsetX, offsetY);
            }
        });
    }

    // ─── Visibility ─────────────────────────────────────────

    namespace
    {
        /// Set by ResetWidget (input thread), consumed by FollowHudAlpha (UI
        /// thread): re-apply the HUD's alpha on the next poll even if it has
        /// not changed, in case something else wrote ours.
        std::atomic<bool> g_hudAlphaReapply{ false };

        constexpr float HUD_ALPHA_POLL_SEC = 0.05f;
    }

    void IntuitionMenu::ResetWidget()
    {
        auto* ui = RE::UI::GetSingleton();
        const bool menuOpen = ui && ui->IsMenuOpen(MENU_NAME);
        logger::info("[Intuition] Widget reset (menu open={})"sv, menuOpen);

        // A menu RE::UI has closed draws nothing whatever we set on it: reopen
        // it. Show() keeps its one-kShow-at-a-time guard.
        if (!menuOpen) {
            Show();
        }

        // The whole bar again on the next push. No forced pipeline run here:
        // the key is the HUD-toggle mod's too, so every HUD toggle comes
        // through, and a forced run can re-draw the wildcard key mid-fight
        // (/code-review #253). A closed menu gets its run from Show().
        RequestResync();
        g_hudAlphaReapply.store(true, std::memory_order_release);

        // Through UpdateVisibility, not SetVisible(true): a paused game, an
        // open dialogue or a disabled widget still hides it. Not while a
        // Wheeler wheel the widget hides behind is up: UpdateVisibility would
        // show it over the wheel until the backend's next push hid it again.
        auto& wheeler = Wheeler::WheelerClient::GetSingleton();
        const bool behindWheel = wheeler.HasRecommendationWheel() && wheeler.IsWheelOpen() &&
                                 IntuitionSettings::GetSingleton().HideWhileWheelOpen();
        if (!behindWheel) {
            HudVisibilityManager::GetSingleton().UpdateVisibility();
        }
    }

    void IntuitionMenu::FollowHudAlpha(float a_interval)
    {
        const bool reapply = g_hudAlphaReapply.exchange(false, std::memory_order_acq_rel);
        m_hudPollAccumSec += a_interval;
        if (!reapply && m_hudPollAccumSec < HUD_ALPHA_POLL_SEC) {
            return;
        }
        m_hudPollAccumSec = 0.0f;
        if (!uiMovie) {
            return;
        }

        // No HUD Menu (a mod that replaces it, or not built yet): full alpha,
        // the old behaviour, rather than a widget that can never show.
        double hudAlpha = 100.0;
        if (auto* ui = RE::UI::GetSingleton()) {
            if (const auto hud = ui->GetMenu(RE::HUDMenu::MENU_NAME); hud && hud->uiMovie) {
                RE::GFxValue alpha;
                if (hud->uiMovie->GetVariable(&alpha, "_root._alpha") && alpha.IsNumber()) {
                    hudAlpha = std::clamp(alpha.GetNumber(), 0.0, 100.0);
                }
            }
        }

        if (!reapply && hudAlpha == m_hudAlphaApplied) {
            return;
        }

        RE::GFxValue root;
        uiMovie->GetVariable(&root, "_root");
        if (!root.IsObject()) {
            return;
        }
        RE::GFxValue::DisplayInfo di;
        root.GetDisplayInfo(&di);
        di.SetAlpha(hudAlpha);
        root.SetDisplayInfo(di);

        // Transitions to and from fully hidden only: a fading HUD would
        // otherwise log every step.
        const bool wasHidden = m_hudAlphaApplied == 0.0;
        const bool nowHidden = hudAlpha == 0.0;
        if (m_hudAlphaApplied < 0.0 || wasHidden != nowHidden) {
            logger::info("[Intuition] Following the HUD: {} (HUD alpha {:.0f})"sv,
                nowHidden ? "hidden" : "shown", hudAlpha);
        }
        m_hudAlphaApplied = hudAlpha;
    }


    namespace
    {
        // Starts true: the first push after startup is always a full one.
        std::atomic<bool> g_resyncRequested{ true };
    }

    void IntuitionMenu::RequestResync() noexcept
    {
        g_resyncRequested.store(true, std::memory_order_release);
    }

    bool IntuitionMenu::ConsumeResync() noexcept
    {
        return g_resyncRequested.exchange(false, std::memory_order_acq_rel);
    }

    void IntuitionMenu::SetVisible(bool a_visible)
    {
        auto* tasks = SKSE::GetTaskInterface();
        if (!tasks) return;

        // Dialogue does not pause the game, so the paused-game rule in
        // HudVisibilityManager lets the widget sit over the conversation. A
        // show during dialogue becomes a hide, here rather than at the call
        // sites because several independent paths re-show the widget
        // (HudVisibilityManager on every menu event, IntuitionBackend when a
        // Wheeler wheel closes, ReapplySettings on hot-reload). The dialogue menu's
        // close is a menu event, and HudVisibilityManager shows it again then.
        if (a_visible) {
            auto* ui = RE::UI::GetSingleton();
            if (ui && ui->IsMenuOpen(RE::DialogueMenu::MENU_NAME)) {
                a_visible = false;
            }
        }

        // Every re-show re-sends the whole bar and forces one pipeline run.
        // After a death-reload the key and the widget disagreed: key 1 equipped
        // the Iron Mace the pipeline had put there, while the widget still read
        // "Healing" from before the death, for 35 s and two presses
        // (2026-09-27 21:02:21-56). The backend skips identical frames, so a
        // push lost while the widget was hidden was never retried. What the
        // widget shows must never depend on it having received every push.
        //
        // On a hidden -> shown TRANSITION only: SetVisible(true) also runs on
        // every menu open/close while the widget is already up, and forcing a
        // pipeline run for each would re-roll wildcards and re-send the bar in
        // a quiet scene for nothing (/code-review #148).
        static std::atomic<bool> s_lastVisible{ false };
        const bool wasVisible = s_lastVisible.exchange(a_visible, std::memory_order_acq_rel);
        if (a_visible && !wasVisible) {
            RequestResync();
            Slot::SlotAllocator::GetSingleton().MarkPageDirty();
        }

        // Only log when visibility actually changes
        if (a_visible != wasVisible) {
            logger::debug("IntuitionMenu::SetVisible({}) queued"sv, a_visible);
        }

        tasks->AddUITask([a_visible]() {
            auto* self = GetSingleton();
            if (!self || !self->uiMovie) {
                logger::warn("IntuitionMenu::SetVisible({}) - singleton or uiMovie null"sv, a_visible);
                return;
            }

            RE::GFxValue root;
            self->uiMovie->GetVariable(&root, "_root");
            if (root.IsObject()) {
                RE::GFxValue::DisplayInfo di;
                root.GetDisplayInfo(&di);
                di.SetVisible(a_visible);
                root.SetDisplayInfo(di);
            }
        });
    }

    // ─── Hot Reload ─────────────────────────────────────────

    void IntuitionMenu::ReapplySettings(const IntuitionConfig& config)
    {
        // Honor the master enable toggle first. When the widget is disabled, hide it
        // and skip the styling work (pointless on a hidden widget). When enabled,
        // ensure it's shown — this re-opens it if the user had just toggled it back
        // on. HudVisibilityManager also gates SetVisible() on IsEnabled(), so a
        // disabled widget stays hidden across pause/menu transitions.
        if (!config.enabled) {
            Hide();
            return;
        }
        Show();  // no-op if already open; re-checks IsEnabled() internally

        // Position + alpha go through the public API (already deferred via AddUITask)
        SetPosition(config.positionX, config.positionY);
        SetWidgetAlpha(config.alpha);

        // Capture remaining settings for a single deferred GFx batch
        float scalePct = config.scale;
        double childAlpha = config.childAlpha;
        int slotEffect = static_cast<int>(config.slotEffect);

        auto* tasks = SKSE::GetTaskInterface();
        if (!tasks) return;

        tasks->AddUITask(
            [scalePct, childAlpha, slotEffect]() {
                auto* self = GetSingleton();
                if (!self || !self->uiMovie || !self->m_widget.IsObject()) {
                    logger::warn("IntuitionMenu::ReapplySettings(config): widget not ready"sv);
                    return;
                }

                // Scale via _root._xscale/_yscale
                RE::GFxValue root;
                self->uiMovie->GetVariable(&root, "_root");
                if (root.IsObject()) {
                    root.SetMember("_xscale", static_cast<double>(scalePct));
                    root.SetMember("_yscale", static_cast<double>(scalePct));
                }

                RE::GFxValue caArg{ childAlpha };
                self->m_widget.Invoke("setChildAlpha", nullptr, &caArg, 1);

                RE::GFxValue seArg{ static_cast<double>(slotEffect) };
                self->m_widget.Invoke("setSlotEffect", nullptr, &seArg, 1);

                logger::info("IntuitionMenu: settings reapplied from config snapshot"sv);
            });
    }

    // ─── Type Mapping ─────────────────────────────────────────

    IntuitionSlotType IntuitionMenu::MapSlotContentType(SlotContentType type)
    {
        switch (type) {
            case SlotContentType::Empty:         return IntuitionSlotType::kEmpty;
            case SlotContentType::NoMatch:       return IntuitionSlotType::kNoMatch;
            case SlotContentType::Spell:         return IntuitionSlotType::kSpell;
            case SlotContentType::Wildcard:      return IntuitionSlotType::kWildcard;
            // 0.24.74: red only for a heal. A consumable that restores no vital
            // (food; fortify, resist, cure potions) is beige, a poison acid
            // green: at low health a blind press on red must give a heal, and
            // it gave Poison of Damage Health as readily.
            case SlotContentType::Potion:        return IntuitionSlotType::kConsumable;
            case SlotContentType::Poison:        return IntuitionSlotType::kPoison;
            case SlotContentType::HealthPotion:  return IntuitionSlotType::kHealthPotion;
            case SlotContentType::MagickaPotion: return IntuitionSlotType::kMagickaPotion;
            case SlotContentType::StaminaPotion: return IntuitionSlotType::kStaminaPotion;
            case SlotContentType::MeleeWeapon:   return IntuitionSlotType::kMeleeWeapon;
            case SlotContentType::RangedWeapon:  return IntuitionSlotType::kRangedWeapon;
            case SlotContentType::Ammo:          return IntuitionSlotType::kRangedWeapon;  // Arrows/bolts use ranged visual
            case SlotContentType::SoulGem:       return IntuitionSlotType::kSpell;  // Use spell visual for soul gems
            // Craft gear gets its own colour (soft violet #C99BFF) rather than
            // borrowing the weapon gold, so a fortify piece is not mistaken for a
            // weapon at a glance. Without a case here it falls to the default and
            // renders as kEmpty — #808080 at 50% ALPHA, the styling for a slot
            // holding nothing, which reads to a player as "no recommendation".
            case SlotContentType::Apparel:       return IntuitionSlotType::kApparel;
            // Torch borrows the weapon gold: it goes in a hand, like a weapon.
            // A colour of its own would need a new TYPE_* in Intuition.as and a
            // rebuilt SWF, which a first cut does not need.
            case SlotContentType::Torch:         return IntuitionSlotType::kMeleeWeapon;
            default:                             return IntuitionSlotType::kEmpty;
        }
    }

    // ─── Detail String Builder ────────────────────────────────

    // How many of this the player is carrying, for the candidate kinds that
    // have a count at all. 0 means "no count to show", not "none left": a spell
    // has no count, and the caller must not print [0] for one.
    static std::int32_t SlotItemCount(
        const Scoring::ScoredCandidate& scored,
        const State::PlayerActorState& playerState)
    {
        if (auto* weapon = scored.TryAs<Candidate::WeaponCandidate>()) {
            // The equipped AMMO's count, not the bow's -- the bow is one bow.
            if (weapon->type == Weapon::WeaponType::Bow)       return playerState.arrowCount;
            if (weapon->type == Weapon::WeaponType::Crossbow)  return playerState.boltCount;
            return 0;
        }
        if (auto* item = scored.TryAs<Candidate::ItemCandidate>())     return item->count;
        if (auto* scroll = scored.TryAs<Candidate::ScrollCandidate>()) return scroll->count;
        if (auto* ammo = scored.TryAs<Candidate::AmmoCandidate>())     return ammo->count;
        if (auto* torch = scored.TryAs<Candidate::TorchCandidate>())   return torch->count;
        return 0;
    }

    std::string IntuitionMenu::BuildSlotDetail(
        const Slot::SlotAssignment& assignment,
        DisplayMode mode,
        const State::PlayerActorState& playerState,
        bool minimalCounts)
    {
        if (!assignment.HasCandidate())
            return "";

        const auto& scored = *assignment.candidate;

        // === Minimal mode: the count, or nothing ===
        // Minimal used to return "" unconditionally, and since Minimal is also
        // the DEFAULT mode that hid every count from anyone who never found the
        // Display Mode dropdown -- including the arrow count this was checked
        // against, which was correct in the log and invisible on screen.
        // A count is the one part of the detail string that changes while you
        // play; a spell's magicka cost and a weapon's damage are properties you
        // learn once. So Minimal keeps that and drops the rest, and bMinimalCounts
        // turns it off for the older name-only widget.
        if (mode == DisplayMode::Minimal) {
            if (!minimalCounts) return "";
            const std::int32_t count = SlotItemCount(scored, playerState);
            return count > 0 ? std::format("[{}]", count) : "";
        }

        std::string detail;

        // === Normal mode: type-specific details ===
        if (auto* spell = scored.TryAs<Candidate::SpellCandidate>()) {
            if (spell->baseCost > 0) {
                detail = std::format("{} MP{}",
                    spell->baseCost,
                    spell->isConcentration ? "/s" : "");
            }
        }
        else if (auto* weapon = scored.TryAs<Candidate::WeaponCandidate>()) {
            if (weapon->type == Weapon::WeaponType::Bow ||
                weapon->type == Weapon::WeaponType::Crossbow) {
                // Ranged: total damage (bow + arrow) + ammo count
                // Rounded, not truncated. The game rounds, and a cast does not:
                // an Iron Sword the inventory calls 9 computes to 8.8 and was
                // printed as 8, which is a different number from the one the
                // player is looking at -- the whole complaint this display
                // change exists to answer (vanilla, 2026-09-23).
                int totalDmg = static_cast<int>(std::lround(
                    weapon->damage + playerState.equippedAmmoDamage));
                detail = std::format("{} dmg", totalDmg);
                int32_t count = (weapon->type == Weapon::WeaponType::Bow)
                    ? playerState.arrowCount : playerState.boltCount;
                if (count > 0) {
                    const char* ammoName = nullptr;
                    if (playerState.equippedAmmoFormID != 0) {
                        if (auto* form = RE::TESForm::LookupByID(playerState.equippedAmmoFormID)) {
                            ammoName = form->GetName();
                        }
                    }
                    if (ammoName && ammoName[0] != '\0') {
                        detail += std::format(" \xC2\xB7 {} x {}", count, ammoName);
                    } else {
                        detail += std::format(" \xC2\xB7 {} {}",
                            count,
                            (weapon->type == Weapon::WeaponType::Bow) ? "arrows" : "bolts");
                    }
                }
            }
            else if (weapon->type == Weapon::WeaponType::Staff) {
                // Staff: charge % only
                if (weapon->hasEnchantment) {
                    detail = std::format("{}%",
                        static_cast<int>(weapon->GetChargePercent() * 100));
                }
            }
            else {
                // Melee: damage + optional charge
                detail = std::format("{} dmg",
                    static_cast<int>(std::lround(weapon->damage)));
                if (weapon->hasEnchantment) {
                    detail += std::format(" \xC2\xB7 {}%",
                        static_cast<int>(weapon->GetChargePercent() * 100));
                }
            }
        }
        else if (auto* item = scored.TryAs<Candidate::ItemCandidate>()) {
            if (item->count > 0) detail = std::format("x{}", item->count);
        }
        else if (auto* scroll = scored.TryAs<Candidate::ScrollCandidate>()) {
            if (scroll->count > 0) detail = std::format("x{}", scroll->count);
        }
        else if (auto* ammo = scored.TryAs<Candidate::AmmoCandidate>()) {
            if (ammo->baseDamage > 0) {
                detail = std::format("{} dmg", static_cast<int>(ammo->baseDamage));
                if (ammo->count > 0)
                    detail += std::format(" \xC2\xB7 x{}", ammo->count);
            } else if (ammo->count > 0) {
                detail = std::format("x{}", ammo->count);
            }
        }

        // === Verbose mode: append the score and its explanation ===
        // R8.4 (0.24.1): the choice score mu and the explanation term (the
        // largest theta n cap term, need x column), or "learned" when no need
        // term is positive; the old engine's context / estimate / prior
        // breakdown is gone. An override shows no score (pinned); a row the
        // Remembrance hold placed was never ranked (no score).
        if (mode == DisplayMode::Verbose && !assignment.IsOverride() && !scored.isRememberedOnly) {
            const auto& t = scored.choice.top[0];
            // The assignment's score, not the held candidate's. The two differ
            // only on a pinned key refreshed from a ranked row: SlotLocker takes
            // the whole row (this run's score with it) but keeps the pinned
            // slot score. Elsewhere they are equal (a Remembrance-only row or
            // the pre-filter lookup replaces only the item data). Display only.
            const double s = assignment.score;
            std::string scores;
            if (t.need >= 0) {
                const auto ni = static_cast<size_t>(t.need);
                const auto ci = static_cast<size_t>(t.col);
                scores = std::format("mu:{:+.1f} {}x{}", s,
                    ni < Core::Needs::kNeedCount ? Core::Needs::kNeeds[ni].id : std::string_view("?"),
                    ci < Core::Effect::kColumnCount ? Core::Effect::kColumns[ci].id : std::string_view("?"));
            } else {
                scores = std::format("mu:{:+.1f} learned", s);
            }
            if (!detail.empty()) {
                detail += std::format(" \xC2\xB7 {}", scores);
            } else {
                detail = scores;
            }
        }

        return detail;
    }
}
