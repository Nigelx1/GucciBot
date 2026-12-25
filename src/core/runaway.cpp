#include "core/runaway.hpp"

#include "absense/compat/bot.hpp"
#include "absense/judge.hpp"
#include "absense/pathfinder/pathfinder.hpp"
#include "ai/job.hpp"
#include "analysis/ac/framewindow.hpp"
#include "analysis/pathfinder.hpp"
#include "core/GucciBot.hpp"
#include "render/renderer.hpp"

#include <Geode/Geode.hpp>

#include <chrono>
#include <limits>

using namespace geode::prelude;

namespace gucci::runaway {

    bool g_on = true;

    namespace {
        // A player's numbers when they were last good.
        struct Good {
            PlayerObject* who = nullptr;
            CCPoint at;
            double yVelocity = 0.0;
            double xVelocity = 0.0;
        };
        Good s_good[2];

        bool s_pending = false;
        std::string s_what;  // for the log: which player, when, which numbers
        int s_caught = 0;
        std::chrono::steady_clock::time_point s_lastRestart{};
        int s_inARow = 0;

        std::string s_testBreak;

        void remember(int i, PlayerObject* p) {
            s_good[i] = {p, p->m_position, p->m_yVelocity, p->m_platformerXVelocity};
        }

        void note(int i, char const* when, std::string const& numbers) {
            s_caught++;
            if (s_pending)
                return;  // the first one is the cause
            s_pending = true;
            s_what = fmt::format("player {}, frame {}, {}: {}", i + 1, GucciEngine::get()->updater.getFrame(), when,
                                 numbers);
        }

        void putBack(int i, PlayerObject* p, char const* when) {
            note(i, when,
                 fmt::format("x {} y {}, node x {} y {}, speed up {}, sideways {}", p->m_position.x, p->m_position.y,
                             p->getPositionX(), p->getPositionY(), p->m_yVelocity, p->m_platformerXVelocity));
            Good const g = s_good[i].who == p ? s_good[i] : Good{p, {0.f, 105.f}};  // GD's own start height
            p->m_position = g.at;
            p->setPosition(g.at);
            p->m_yVelocity = g.yVelocity;
            p->m_platformerXVelocity = g.xVelocity;
            if (!std::isfinite(p->getRotation()))
                p->setRotation(0.f);
        }

        // 0 or 1 for the level's own players, -1 for anyone else. Player 2
        // only in a dual: outside one its numbers mean nothing.
        int indexOf(PlayerObject* p) {
            auto* pl = PlayLayer::get();
            return !pl ? -1 : p == pl->m_player1 ? 0 : p == pl->m_player2 && pl->m_gameState.m_isDualMode ? 1 : -1;
        }

        bool testBreaks(std::string_view when, PlayerObject* p) {
            if (s_testBreak.empty() || !s_testBreak.starts_with(when) || indexOf(p) != 0)
                return false;
            float const bad = s_testBreak.ends_with("inf")   ? std::numeric_limits<float>::infinity()
                              : s_testBreak.ends_with("far") ? -3.0e12f
                                                             : std::numeric_limits<float>::quiet_NaN();
            if (s_testBreak.find("speed") != std::string::npos) {
                p->m_yVelocity = bad;
            } else {
                p->m_position = CCPoint(bad, bad);
                p->CCNode::setPosition(CCPoint(bad, bad));
            }
            s_testBreak.clear();
            return true;
        }
    }  // namespace

    void tickTop(PlayLayer* pl) {
        if (!g_on || !pl)
            return;
        PlayerObject* const players[2] = {pl->m_player1, pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr};
        for (int i = 0; i < 2; i++) {
            auto* p = players[i];
            if (!p)
                continue;
            if (good(p))
                remember(i, p);
            else
                putBack(i, p, "before a tick");
        }
    }

    bool beforeMove(PlayerObject* p, float& dt) {
        if (!s_testBreak.empty() && s_testBreak == "step_nan" && indexOf(p) == 0) {
            dt = std::numeric_limits<float>::quiet_NaN();
            s_testBreak.clear();
        }
        if (std::isfinite(dt) || !g_on)
            return true;
        int const i = indexOf(p);
        if (i < 0)
            return true;
        note(i, "a move's length", fmt::format("{}", dt));
        return false;
    }

    void afterMove(PlayerObject* p) {
        testBreaks("move_", p);
        if (g_on && !good(p))
            if (int const i = indexOf(p); i >= 0)
                putBack(i, p, "after a move");
        testBreaks("late_", p);
    }

    bool pending() {
        return s_pending;
    }

    void serviceFrame(PlayLayer* pl) {
        if (!s_pending || (pl && pl->m_isPaused))  // behind the pause menu it waits
            return;
        s_pending = false;
        auto* gb = GucciEngine::get();
        if (!pl)
            return;

        auto* cbf = Loader::get()->getLoadedMod("syzzi.click_between_frames");
        log::error("[GucciBot] the player's numbers broke ({}); mode {}, {} TPS, Click Between Frames {}", s_what,
                   static_cast<int>(gb->mode), gb->updater.m_tps,
                   !cbf                                        ? "not there"
                   : cbf->getSettingValue<bool>("soft-toggle") ? "paused"
                                                               : "on");

        // What was driving the game, stopped as its own Stop button does it.
        std::string who;
        if (auto& apf = ::Bot::get()->pathfinder(); apf.isRunning()) {
            apf.stop("the player's position broke");
            who = "The Pathfinder";
        } else if (auto* classic = Pathfinder::get(); classic->active) {
            classic->cancel();
            who = "The Pathfinder";
        } else if (::Bot::get()->frameWindow().running()) {
            // Calculate puts the game back itself.
            gb->cancelAnalysis();
            Notification::create("Calculate stopped: the player's position broke", NotificationIcon::Warning, 4.f)
                ->show();
            return;
        } else if (gucci::ai::job::holdsGame()) {
            gucci::ai::job::cancelHolder();
            who = "The AI";
        }
        if (auto* sl = SLRenderer::get(); sl->isRecording()) {
            sl->flushAndStop("the player's position broke");
            who = "The render";
        }
        if (gb->mode == GucciEngine::Mode::Playing) {
            gb->setMode(GucciEngine::Mode::Idle);
            if (who.empty())
                who = "Playback";
        }

        if (pl == SLRenderer::get()->m_quittingLayer || pl->m_hasCompletedLevel)
            return;
        // Again within two seconds: the checkpoint it goes back to may be
        // what's broken, so from the level's start this time.
        auto const now = std::chrono::steady_clock::now();
        s_inARow = now - s_lastRestart < std::chrono::seconds(2) ? s_inARow + 1 : 0;
        s_lastRestart = now;
        if (s_inARow > 0)
            pl->fullReset();
        else
            pl->resetLevel();
        if (s_inARow > 1)
            return;  // said already
        Notification::create(who.empty() ? std::string("The player's position broke, so the attempt was restarted")
                                         : who + " stopped: the player's position broke. The attempt was restarted",
                             NotificationIcon::Warning, 4.f)
            ->show();
    }

    bool setTestBreak(std::string const& what) {
        static constexpr std::string_view kWords[] = {"",         "step_nan", "move_nan",       "move_inf",
                                                      "move_far", "late_nan", "late_inf",       "late_far",
                                                      "move_speed_nan",       "late_speed_nan"};
        for (auto w : kWords)
            if (w == what) {
                s_testBreak = what;
                return true;
            }
        return false;
    }

    std::string const& testBreak() {
        return s_testBreak;
    }

    int caught() {
        return s_caught;
    }

}  // namespace gucci::runaway
