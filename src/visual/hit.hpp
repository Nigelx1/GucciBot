#pragma once

#include <cstdint>

namespace gucci::visual {

    // What the player ran into when Calculate moved a click just past one end
    // of its window (analysis/ac/framewindow.cpp): what someone playing it has
    // to see to time it.
    struct Hit {
        static constexpr int kWhole = 4;  // not one side of it
        int32_t uid = 0;                  // GD's number for it; 0: nothing there
        int side = kWhole;                // of a solid (scores.hpp, Side)
        uint32_t tick = 0;                // when
    };

} // namespace gucci::visual
