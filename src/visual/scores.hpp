#pragma once

// A look at the level (shot.hpp) and a model (model.hpp) in, numbers out. No
// Geode, no GL: tools/run_visual_tests.cpp runs it offline, and the game runs
// it on a thread of its own.

#include "visual/model.hpp"
#include "visual/shot.hpp"

#include <utility>
#include <vector>

namespace gucci::visual {

    enum Side : uint8_t { Up, Down, Left, Right };

    // One thing on screen; touching ones of a kind are one.
    struct Seen {
        Kind kind = Kind::None;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // pixels, x1/y1 one past
        float visible = 0.f;    // how much of its outline shows, 0 to 1
        float standsOut = 0.f;  // 0: looks like what's around it
        float clutter = 0.f;
        float chance = 1.f;     // to see it in time
        float weight = 0.f;     // how much it counts now
    };

    // What one look says about one of GD's objects: the raw scores, so other
    // weights need no new pass over the level (total.hpp).
    struct Track {
        static constexpr uint8_t kClosed = 255;
        int32_t uid = 0;
        Kind kind = Kind::None;
        uint8_t visible = 0, standsOut = 0, clutter = 0;  // 0 to 255
        // A solid's sides (Side), each on its own, 0 to 254: only the one an
        // icon comes to matters. kClosed: something is right up against it.
        uint8_t side[4] = {kClosed, kClosed, kClosed, kClosed};
        float x = 0.f, y = 0.f, w = 0.f, h = 0.f;         // its box in the level, by its middle
    };

    struct Scores {
        uint32_t tick = 0;
        double seconds = 0.0;
        float percent = 0.f;
        float dark = 0.f, flash = 0.f;
        float difficulty = 0.f;  // now: 0 is all in plain sight
        // Weighted means over what counts now, for the panel.
        float visible = 1.f, standsOut = 1.f, clutter = 0.f;
        std::vector<Seen> things;
        // Which of `things` each object on screen is part of, by GD's number
        // for it (Thing::uid).
        std::vector<std::pair<int32_t, uint16_t>> of;
        std::vector<Track> tracks;    // everything scored, the icons too
        std::vector<int32_t> others;  // on screen, but not scored
        Shot::At icon[2];
    };

    // The lightness of the last look in coarse blocks (Flashing).
    struct Before {
        int w = 0, h = 0;
        std::vector<float> light;
    };

    Scores score(Shot const& shot, Model const& model, Before& before);

    // The chance to see a thing in one glance.
    float chanceOf(Model const& m, float visible, float standsOut, float clutter, float dark, float flash);

} // namespace gucci::visual
