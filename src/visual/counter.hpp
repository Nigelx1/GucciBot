#pragma once

// Visual difficulty while a level plays: takes a look now and then, has it
// scored on a thread of its own, and keeps the results by tick.

#include "visual/scores.hpp"

#include <cstdint>
#include <memory>
#include <vector>

class PlayLayer;

namespace gucci::visual {

    // One look's numbers, kept for the whole level.
    struct Sample {
        uint32_t tick = 0;
        float seconds = 0.f;
        float percent = 0.f;
        float difficulty = 0.f;
        float visible = 1.f, standsOut = 1.f, clutter = 0.f, dark = 0.f, flash = 0.f;
    };

    class Counter {
    public:
        static Counter& get();

        void setOn(bool on);
        bool on() const { return m_on; }
        // Whether it looks right now: not while Calculate, a Pathfinder, the
        // AI or a render has the level. What they play isn't what's played.
        bool looking() const;

        // From the node in the level, once a frame, before anything of
        // GucciBot is drawn.
        void frame(PlayLayer* pl);
        // Another level, another macro or another model: from nothing.
        void forget();
        // A level opened, or closed. A closed one is still drawn while the
        // screen fades: no looks then, they went into the next level's.
        void enter();
        void leave();

        // Waits for every look's result (the measuring pass: no look is left
        // out). Otherwise one is skipped while the thread is still busy.
        void setWait(bool wait) { m_wait = wait; }
        // Until nothing is left to score.
        void drain();

        // The newest result, or null: what the outlines and the panel show.
        std::shared_ptr<Scores const> latest() const { return m_latest; }
        std::vector<Sample> const& samples() const { return m_samples; }
        // The chance to see what comes next, over the last half second.
        float chance(uint32_t tick) const;

        // Looks a second of level time.
        static constexpr double kLooks = 12.0;

    private:
        void take();  // what the thread has finished
        void keep(Scores const& s);

        bool m_on = false, m_wait = false, m_open = false;
        double m_lastLook = -1.0;
        std::shared_ptr<Scores const> m_latest;
        std::vector<Sample> m_samples;  // by tick
    };

} // namespace gucci::visual
