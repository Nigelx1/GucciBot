// GucciBot's master switch. What it does and why it waits for the level to
// close: core/bot_switch.hpp.

#include "core/bot_switch.hpp"

#include "absense/glue.hpp"
#include "ai/job.hpp"
#include "ai/pilot.hpp"
#include "analysis/ac/shim.hpp"
#include "analysis/ac/framewindow.hpp"
#include "analysis/pathfinder.hpp"
#include "audio/bigbrrr.hpp"
#include "core/GucciBot.hpp"
#include "core/mcp_only.hpp"
#include "core/platform.hpp"
#include "hacks/player_box.hpp"
#include "hooks/util_midhook.hpp"
#include "legacy/game.hpp"
#include "mcp/mcp_server.hpp"
#include "render/renderer.hpp"
#include "trainers/videomode.hpp"
#include "ui/ui.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/FMODAudioEngine.hpp>

#include <string_view>
#include <vector>

using namespace geode::prelude;

namespace gucci::botswitch {

    namespace {

        bool s_wanted = true;
        bool s_takenOut = false;
        bool s_loaded = false;
        // The Geode hooks this switch disabled, so turning it back on enables
        // exactly those and nothing that was off for another reason.
        std::vector<Hook*> s_disabledHooks;

        // The hooks that stay in while GucciBot is off, by Geode's display
        // name: what the menu needs to open and draw its switch. Every one of
        // imgui-cocos's (it is built into GucciBot, so its hooks are
        // GucciBot's): the draw, keyboard, mouse wheel, text and touch input.
        // GucciBot's own keyboard hook shares the keyboard name and has to
        // stay anyway, for the menu key, and its touch hook (ui/touch.cpp, on
        // every platform since 2026-10-23) shares the touch name and has to
        // stay too, so a tap reaches the switch. imgui-cocos draws from
        // swapBuffers on Windows and iOS and from drawScene elsewhere; where
        // it is drawScene, GucciBot's own drawScene hooks share the name and
        // stay in too, and step aside themselves (engine_updater.cpp,
        // trainer_core.cpp).
        constexpr std::string_view kMenuHooks[] = {
            "cocos2d::CCEGLView::swapBuffers",
            "cocos2d::CCEGLView::toggleFullScreen",
            // The cursor shows while the menu is open (ui/cursor.cpp, Windows).
            "cocos2d::CCEGLView::showCursor",
            "cocos2d::CCEGLView::toggleLockCursor",
#if !defined(GEODE_IS_WINDOWS) && !defined(GEODE_IS_IOS)
            "cocos2d::CCDirector::drawScene",
#endif
            "cocos2d::CCKeyboardDispatcher::dispatchKeyboardMSG",
            "cocos2d::CCKeyboardDispatcher::updateModifierKeys",  // the menu key on a Mac (Option)
            // Back while a menu text box is typed in lets go of the box
            // instead of reaching the game (ui/search.cpp).
            "cocos2d::CCKeypadDispatcher::dispatchKeypadMSG",
            "cocos2d::CCMouseDispatcher::dispatchScrollMSG",
            "cocos2d::CCIMEDispatcher::dispatchInsertText",
            "cocos2d::CCIMEDispatcher::dispatchDeleteBackward",
            "cocos2d::CCTouchDispatcher::touches",
            "PauseLayer::customSetup",  // the menu's button on a phone
        };

        bool menuNeeds(Hook* hook) {
            auto const name = hook->getDisplayName();
            for (auto const& keep : kMenuHooks)
                if (name == keep)
                    return true;
            return false;
        }

        void ensureLoaded() {
            if (s_loaded)
                return;
            s_loaded = true;
            s_wanted = Mod::get()->getSavedValue<bool>(kSaveKey, true);
        }

        bool levelOpen() {
            return PlayLayer::get() || LevelEditorLayer::get();
        }

        // Something GucciBot started is still winding down. Each was told to
        // stop when the switch went off; these finish over the next frames
        // (a render drains its encoder, Calculate walks the player back).
        bool stillStopping() {
            auto* gb = GucciEngine::get();
            auto* sl = SLRenderer::get();
            if (sl->isRecording() || sl->m_recordThread.joinable() || sl->m_shouldStart)
                return true;
            auto& analyzer = ::Bot::get()->frameWindow();
            if (analyzer.running() || analyzer.returning() || gb->fwAnalyzing)
                return true;
            if (Pathfinder::get()->active)
                return true;
            if (absense::isRunning() || absense::startPending())
                return true;
            return false;
        }

        // Everything GucciBot can be in the middle of, stopped the way its
        // own buttons stop it. Runs the moment the switch goes off, while
        // GucciBot is still fully in the game, so each one winds down through
        // its own path (the render's teardown and Calculate's walk back need
        // the hooks that are about to come out).
        void stopEverything() {
            auto* gb = GucciEngine::get();
            // Assistant Access first: a tool call waiting for the game is
            // answered before the server goes, so stopping can't wait on it,
            // and nothing it asks for starts after the rest has stopped.
            ui::suspendAssistantAccess();

            // The AI pilot's run, as Legit only stops it (legit.cpp stopRuns),
            // before the pause below: it holds the game paused at the level's
            // start, and cancelling it puts that pause back. Left alone it
            // froze uncancelled while the game was unpaused under it, and
            // carried on over a changed game once switched back on.
            if (int const job = gucci::ai::pilot::live().job)
                (void)gucci::ai::job::cancel(job);

            if (gb->fwAnalyzing)
                gb->cancelAnalysis();
            auto& analyzer = ::Bot::get()->frameWindow();
            if (analyzer.running())
                analyzer.cancel();
            if (analyzer.returning())
                analyzer.stopReturn();
            if (Pathfinder::get()->active)
                Pathfinder::get()->cancel();
            absense::stopPathfinder();

            auto* sl = SLRenderer::get();
            sl->m_shouldStart = false;
            sl->m_startOnNextLevel = false;
            if (sl->isRecording())
                sl->flushAndStop("GucciBot was switched off (Disable bot)");

            // Recording keeps what it recorded: going idle leaves the macro
            // in memory, ready to save.
            if (!gb->isIdle())
                gb->setMode(GucciEngine::Mode::Idle);
            // Frame advance would otherwise hold the game still with no key
            // left to let it go.
            gb->updater.setPaused(false);

            // The two things GucciBot plays outside a level.
            if (gb->jupiterVideoModeEnabled || gb->trainerVideoModeEnabled) {
                gb->jupiterVideoModeEnabled = false;
                gb->trainerVideoModeEnabled = false;
                videomode::drawOverlay();  // with the mode off: stops the decoder, frees the texture
            }
            if (BigBrrrManager::get()->enabled)
                BigBrrrManager::get()->setEnabled(false);
        }

        // Every Geode hook GucciBot owns, bar the menu's, off. In an MCP-only
        // test launch, bar the ones it keeps too (core/mcp_only.hpp).
        void disableHooks() {
            int count = 0;
            bool const mcpOnly = mcponly::launch();
            for (auto* hook : Mod::get()->getHooks()) {
                if (!hook->isEnabled() || menuNeeds(hook) || (mcpOnly && mcponly::kept(hook)))
                    continue;
                if (auto res = hook->disable(); res.isErr()) {
                    log::error("[GucciBot] switch: hook {} would not come out: {}", hook->getDisplayName(),
                               res.unwrapErr());
                    continue;
                }
                s_disabledHooks.push_back(hook);
                ++count;
            }
            log::info("[GucciBot] switch: {} hooks out, {} left in for the menu", count,
                      Mod::get()->getHooks().size() - count);
        }

        void enableHooks() {
            for (auto* hook : s_disabledHooks) {
                if (auto res = hook->enable(); res.isErr())
                    log::error("[GucciBot] switch: hook {} would not go back in: {}", hook->getDisplayName(),
                               res.unwrapErr());
            }
            s_disabledHooks.clear();
        }

        // Sets the master channel group's pitch, as updateAudioSpeedhack does,
        // and reads it back (-1 when FMOD isn't there to set).
        float setGamePitch(float pitch) {
            auto* fmod = FMODAudioEngine::get();
            FMOD::ChannelGroup* master = nullptr;
            if (!fmod || !fmod->m_system || fmod->m_system->getMasterChannelGroup(&master) != FMOD_OK || !master)
                return -1.f;
            master->setPitch(pitch);
            float now = -1.f;
            master->getPitch(&now);
            return now;
        }

        void takeOut() {
            auto* gb = GucciEngine::get();
            playerbox::letGo();
            legacy::levelClosed(); // back at the next restart, if the bot is on by then
            gb->enabled = false;
            // Hands Click Between Frames and Superb Input Precision back
            // whatever GucciBot paused (enabled is false now, so it wants
            // nothing paused). drawScene called this every frame; with that
            // hook out, service() calls it from here on.
            gb->syncInputMods();
#if GB_RAW_SITES
            setEngineCodeIn(false);
#endif
            disableHooks();
            s_takenOut = true;
            // The game's audio pitch back to normal. Only drawScene's
            // updateAudioSpeedhack sets it (engine_updater.cpp), and with that
            // hook out (or stepping aside, where the menu keeps it) nothing
            // would: the speedhack's pitch stayed on a game running at normal
            // speed. putBack's first drawScene sets the speed's pitch again.
            float const pitch = setGamePitch(1.f);
            log::info("[GucciBot] Switched off: out of the game until it is switched back on (audio pitch {:.2f})",
                      pitch);
        }

        void putBack() {
            auto* gb = GucciEngine::get();
            enableHooks();
#if GB_RAW_SITES
            // The first time after a launch with the switch off, this places
            // them (hooks/util_midhook.hpp).
            setEngineCodeIn(true);
#endif
            gb->enabled = true;
            s_takenOut = false;
            // The speed's pitch straight away (takeOut set it to 1), rather
            // than on the next drawn frame.
            gb->updater.updateAudioSpeedhack();
            // Diagnostics still had the launch's check, which expected nothing
            // and said the bot is switched off.
            gb->runSelfCheck();
            ui::resumeAssistantAccess();
            log::info("[GucciBot] Switched on: back in the game ({} midhooks, {} patches placed so far)",
                      g_midhookAttempts - g_midhookFailures - g_midhooksNotBackIn,
                      g_patchAttempts - g_patchFailures - g_patchesNotBackIn);
        }

    } // namespace

    bool wanted() {
        ensureLoaded();
        return s_wanted;
    }

    bool takenOut() {
        return s_takenOut;
    }

    void request(bool on) {
        ensureLoaded();
        if (mcponly::launch())
            return;  // stays out for the whole launch (core/mcp_only.hpp)
        if (on == s_wanted)
            return;
        if (on && GucciEngine::get()->standingDown)
            return;
        s_wanted = on;
        Mod::get()->setSavedValue<bool>(kSaveKey, on);
        // Only while GucciBot is still in: when it is already out there is
        // nothing running to stop.
        if (!on && !s_takenOut)
            stopEverything();
        // Changed its mind before leaving the level: it never went out, so
        // only Assistant Access (stopped above) has to come back.
        if (on && !s_takenOut)
            ui::resumeAssistantAccess();
        service();
    }

    const char* waitingFor() {
        ensureLoaded();
        if (s_wanted != s_takenOut)
            return nullptr;  // settled
        if (levelOpen())
            return s_wanted ? "GucciBot comes back on when you leave this level."
                            : "GucciBot has stopped, and leaves the game when you leave this level. Until then "
                              "its hacks stay as they are.";
        if (!s_wanted)
            return "Waiting for GucciBot to finish stopping...";
        return nullptr;
    }

    void service() {
        ensureLoaded();
        auto* gb = GucciEngine::get();
        if (s_takenOut) {
            // One compare once settled: a pause a crash left behind, or the
            // first frame after a launch with the switch off.
            gb->syncInputMods();
        }
        if (s_wanted != s_takenOut)
            return;  // settled
        if (mcponly::launch())
            return;  // out for the whole launch, whatever was saved
        if (levelOpen())
            return;
        if (!s_wanted) {
            if (stillStopping())
                return;
            takeOut();
        } else {
            if (gb->standingDown)
                return;
            putBack();
        }
    }

    void applyAtLaunch() {
        ensureLoaded();
        // An MCP-only test launch (core/mcp_only.hpp): out from the start like
        // a launch with the switch off, except Assistant Access stays on and
        // the hooks it keeps stay in. Never saved.
        if (mcponly::launch()) {
            GucciEngine::get()->enabled = false;
            disableHooks();
            s_takenOut = true;
            std::string names;
            int in = 0;
            for (auto* hook : Mod::get()->getHooks()) {
                if (!hook->isEnabled())
                    continue;
                ++in;
                if (!names.empty())
                    names += ", ";
                names += hook->getDisplayName();
            }
            log::info("[GucciBot] MCP-only test launch: no midhook or patch placed, {} hooks left in: {}", in,
                      names);
            mcp::mcpFileLog(fmt::format("[mcp only] GUCCIBOT_MCP_ONLY: engine off, no midhook or patch placed; "
                                        "{} hooks left in: {}",
                                        in, names));
            return;
        }
        if (s_wanted)
            return;
        // No midhook or patch went in (util_midhook/util_patch read the same
        // saved value); the Geode hooks did, while the mod loaded, and come
        // out here, before the game has run any of them. Click Between Frames
        // is seen to on the first frame (service()).
        GucciEngine::get()->enabled = false;
        disableHooks();
        s_takenOut = true;
        log::info("[GucciBot] Switched off at launch: nothing placed, hooks out");
    }

} // namespace gucci::botswitch
