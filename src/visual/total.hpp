#pragma once

// A level's difficulty, how it looks included: the hours one and the same very
// good player would need to beat it. The longer they've been at a level, the
// less their clicks are off (model.hpp). A click lands when it's off by less
// than its window (Calculate); one on something that couldn't be seen in time
// is made from memory, and off by more. A miss starts over.
//
// Working from the attempts it takes is NaN GD's idea (L*), counting precision
// and visuals together zXdasfsa2's (GD Math). The way they are put together
// here is GucciBot's own.
//
// No Geode: tools/run_visual_tests.cpp runs it offline.

#include "analysis/ac/lstar.hpp"
#include "visual/hit.hpp"
#include "visual/scores.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace gucci::visual {

    // A look, as much of it as the whole level needs. The lists go by uid.
    struct Look {
        uint32_t tick = 0;
        float seconds = 0.f, percent = 0.f;
        float dark = 0.f, flash = 0.f;
        Shot::At icon[2];
        std::vector<Track> tracks;
        std::vector<int32_t> others;
    };
    Look keep(Scores const& s);

    // Whether what a click is about was seen in time, and what was against it
    // (0 to 1 each; `late`: it wasn't there yet in the time there was to look).
    struct ClickSeen {
        float chance = 1.f;
        float covered = 0.f, blends = 0.f, clutter = 0.f, dark = 0.f, flash = 0.f, late = 0.f;
        float percent = 0.f;  // how far into the level it is
    };
    // A click, and what ends its window on either side.
    struct Asked {
        uint32_t tick = 0;
        std::vector<Hit> hits;
        int icon = -1;  // the one it's for in a 2-player level (0 or 1)
    };
    // What a click is about: what it hits when it's early and when it's late,
    // the orb it's for, and the icon itself (uid -1, -2).
    struct Cause {
        int32_t uid = 0;
        int side = Hit::kWhole;
        float when = 0.f;  // how many seconds after the click
        float weight = 1.f, chance = 1.f;
        ClickSeen why;
    };
    // The looks are in the order of their ticks, up to the last hit at least.
    std::vector<Cause> causesOf(std::vector<Look> const& looks, Asked const& click, Model const& m);
    // All of it together, for each click.
    std::vector<ClickSeen> seenInTime(std::vector<Look> const& looks, std::vector<Asked> const& clicks, Model const& m);
    // Hits later than this after the click aren't about it any more: there's
    // time to see them, and to click again.
    inline constexpr float kFarOff = 2.f;

    // How wide a click's window counts here. Every click does, the easy ones too,
    // and Calculate stops looking for a wide one's ends: where it did, the
    // window goes on to where the usual search would have stopped (kFar frames
    // each way at 240 TPS, that long at any other), and none counts as wider.
    // So the number doesn't hang on how far a run was told to look.
    struct Window {
        double frames = 0.0;
        int64_t low = 0, high = 0;                  // its first and last good frame, from the click
        bool openEarly = false, openLate = false;   // the search ended before the window did
        bool stopped = false;                       // the count did (Max window)
    };
    inline constexpr double kFar = 14.0;
    double countedFrames(Window const& w, double tps);

    struct Click {
        uint32_t tick = 0;
        ClickSeen seen;
        // If the level ended here, in hours, as numbers go up during a run;
        // `plain`: with everything in plain sight.
        float hours = 0.f, plain = 0.f;
        // What it costs whoever beats the level by then, in nats; `timing` is
        // the part its window alone would.
        float nats = 0.f, timing = 0.f;
    };
    struct Level {
        std::vector<Click> clicks;  // by tick
        float hours = 0.f, plain = 0.f;
        float attempts = 0.f;
        double tps = 240.0;
        explicit operator bool() const { return !clicks.empty(); }
        // The last click up to a tick, or null.
        Click const* at(uint32_t tick) const;
    };
    // `inputs` as L* takes them, one ClickSeen for each. Takes a moment on a
    // long level.
    Level levelOf(std::vector<lstar::Input> const& inputs, std::vector<ClickSeen> const& seen, double tps, Model const& m);

    // How many attempts players count for one of the built-in model's hours
    // (2026-12-28, Nigel's idea: real playing time). From 10,106 completions
    // on the Geometry Dash Demon Ladder (gdladder.com), 485 list levels by 1,602
    // players, compared only inside each player's own list: on the 19 levels
    // measured here too, the hours and the real attempts agree in order (0.95),
    // typically within a factor of 1.7. No other constants did better, so
    // they weren't changed for it.
    inline constexpr float kAttemptsAnHour = 360.f;

    // Nobody plays like that: a macro's timing, not a person's.
    inline constexpr float kNever = 10000.f;
    std::string inWords(float hours);  // "8.4 hours"
    std::string inShort(float hours);  // "8.4 h"
    std::string about(float number);   // "15,000", to two digits

    // How hard it is over the level's time, in nats a second: what each click
    // costs, spread over the moment around it.
    struct Curve {
        static constexpr float kPerSecond = 30.f;
        std::vector<float> timing, visuals;  // one a thirtieth of a second, from 0
        float most = 0.f;                    // of the two together
        // The same by where in the level, every half percent (the progress
        // bar, the card); 1 is the hardest spot.
        static constexpr int kParts = 200;
        std::array<float, kParts> timingAt{}, visualsAt{};
    };
    Curve curveOf(Level const& level);

    // Levels everybody knows, with what the built-in model makes of them
    // (measured in the game, one macro each), so a number says something:
    // "Between Bloodbath (12 hours) and Kenos (132 hours)". Measured again
    // whenever the model changes.
    struct Known {
        char const* name;
        float hours;
    };
    std::span<Known const> knownLevels();
    std::string comparedTo(float hours, std::span<Known const> known);

} // namespace gucci::visual
