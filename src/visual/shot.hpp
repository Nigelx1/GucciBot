#pragma once

// One look at the level for visual difficulty (src/visual): the picture a
// player sees, small, and which pixel belongs to which thing that has to be
// seen. Plain data, no Geode, so the scores can be tested without the game.

#include <cstdint>
#include <vector>

namespace gucci::visual {

    // What a thing on screen is to a player. The model file has a weight for
    // each (model.hpp).
    enum class Kind : uint8_t { None, Hazard, Block, Orb, Pad, Portal, Icon, Count };

    struct Thing {
        int32_t uid = 0;  // GD's own number for the object; -1 and -2 are the icons
        Kind kind = Kind::None;
        float x = 0.f, y = 0.f;  // its middle, in the level
        float w = 0.f, h = 0.f;  // how big, in the level
    };

    struct Shot {
        uint32_t tick = 0;
        double seconds = 0.0;  // the level's own clock
        float percent = 0.f;
        int w = 0, h = 0;
        std::vector<uint8_t> rgba;  // w * h * 4, the top row first
        std::vector<uint16_t> ids;  // w * h: 0, or 1 + the index in `things`
        std::vector<Thing> things;
        float unit = 1.f;           // pixels per level unit
        float iconX = 0.f, iconY = 0.f;  // the first icon, pixels from the top left
        float speed = 350.f;        // how fast things come at it, pixels a second; below 0: from the left
        // The icons (the second one's only in dual).
        struct At {
            float x = 0.f, y = 0.f;    // in the level
            float px = 0.f, py = 0.f;  // in the picture
            bool there = false;
        };
        At icon[2];
    };

} // namespace gucci::visual
