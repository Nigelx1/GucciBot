#pragma once

// Measures a level's difficulty (total.hpp) for the macro that's loaded: plays
// it through once, as fast as it can be drawn, looks at the level at the same
// ticks every time, and puts what was seen together with Calculate's windows.
// What was seen is kept with the windows, in their file next to the macro.

#include "visual/total.hpp"

#include <chrono>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class PlayLayer;

namespace gucci::visual {

    // Calculate, a Pathfinder, the AI or a render has the level.
    bool levelInUse();

    class Meter {
    public:
        static Meter& get();

        // What has to be done first, or "" when it can start.
        std::string missing() const;
        // Calculate goes first when some clicks have no window yet, or one from
        // before windows said what ends them.
        bool start();
        void stop(std::string why, bool restart = true);

        bool playing() const { return m_playing; }
        bool waiting() const { return m_waiting; }  // for Calculate
        // How many ticks the next drawn frame runs while it's playing: just up
        // to the next look.
        int ticks(uint32_t at) const;
        // Whether a look is due on this tick.
        bool due(uint32_t at) const { return at % step() == 0 && at != m_lastLook; }
        void took(uint32_t at) {
            m_restarted |= m_lastLook != UINT32_MAX && at < m_lastLook;
            m_lastLook = at;
        }

        // Once a drawn frame, from the node in the level (node.cpp).
        void frame(PlayLayer* pl);
        // A look has been scored (counter.cpp).
        void feed(Scores const& s);
        void leave();
        // Something else is about to use the level: a run ends here, with the
        // player's own mode back before the other one looks at it.
        void makeWay();
        // The total, whenever what it's made of has changed (frame() and the
        // card call it; it does nothing otherwise).
        void add();

        // For the loaded macro: empty before it's measured, and once its
        // clicks have changed.
        Level const& level() const { return m_fits ? m_level : m_none; }
        Curve const& curve() const { return m_curve; }
        // Whether those numbers are this level's.
        bool of(PlayLayer* pl) const;
        bool adding() const { return m_adding; }
        // The last run's outcome, or what's in the way.
        std::string const& says() const { return m_says; }
        // The last run ended early: says() has why.
        bool stopped() const { return m_stopped; }
        // How a run ended, to tell the player once: "" the rest of the time.
        std::string takeNews() { return std::exchange(m_news, {}); }

        // What was seen, as it's kept (analysis/ac/framewindow.cpp).
        struct Kept {
            int model = 0;       // Model::version
            uint64_t macro = 0;  // its clicks
            std::string level;
            std::vector<std::pair<uint32_t, ClickSeen>> clicks;  // by tick
        };
        Kept const& kept() const { return m_kept; }
        bool fits() const;  // the loaded macro
        void restore(Kept k);

        // Every look as text, for tuning the model offline (tools/).
        void saveLooks(std::string path) { m_saveTo = std::move(path); }

    private:
        uint32_t step() const;
        void play();
        void judge(bool rest);
        void finish(PlayLayer* pl);
        void putBack();
        void hideOurs(PlayLayer* pl);

        std::vector<geode::Ref<cocos2d::CCNode>> m_hidden;  // hideOurs
        bool m_playing = false, m_waiting = false, m_adding = false, m_fits = false;
        int m_waited = 0;
        uint32_t m_lastLook = UINT32_MAX, m_lastAt = UINT32_MAX;  // the tick of the last look, and of the last drawn frame
        bool m_restarted = false;  // since play()
        std::vector<Look> m_looks;       // the last few seconds
        std::vector<Asked> m_clicks;     // the ones with a window, still to be judged
        Kept m_kept, m_last;  // m_last: from before the run that's going
        Level m_level, m_none;
        Curve m_curve;
        uint64_t m_addedFrom = 0;  // what m_level was worked out from
        std::chrono::steady_clock::time_point m_addNext{};
        unsigned m_round = 0;
        bool m_stopped = false, m_finished = false;  // finished: its number isn't told yet
        std::string m_says, m_news, m_saveTo;
        std::unique_ptr<std::ofstream> m_file;

        struct Before {
            int mode = 0;
            bool counter = false, lockDelta = true, paused = false, muted = false;
        } m_before;
    };

} // namespace gucci::visual
