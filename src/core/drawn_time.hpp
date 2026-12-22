#pragma once

// The time GD's animations get while Frame extrapolation draws frames between
// two ticks, as plain arithmetic without Geode, so the offline test can check
// it (tools/run_drawntime_tests.cpp).
//
// GD hands PlayLayer::updateVisibility the level time of the ticks an update
// ran; saws, level particles, enter and area effects add it up. A frame drawn
// between two ticks shows the level part of the way into the next one, so it
// gets that part, and the update that runs the tick only what is left of it.
// However many updates and frames there are, at any TPS and Game speed, what
// was handed out adds up to the ticks that ran plus the part of a tick the
// last frame is ahead of them.

#include <algorithm>

namespace gucci {

    class DrawnTime {
    public:
        // The time for one updateVisibility. `ran`: level time of the ticks
        // just run, 0 on a frame between two. `waiting`: level time that has
        // passed since the last of them, drawn up to one `tick` ahead.
        double advance(double ran, double waiting, double tick) {
            // How far ahead the last drawn frame still is. It can be further
            // than this one gets (waiting time was dropped, the TPS went up):
            // the animations then stand still until the ticks catch up.
            double const ahead = m_ahead - ran;
            m_ahead = std::max(ahead, std::clamp(waiting, 0.0, tick));
            return m_ahead - ahead;
        }

    private:
        double m_ahead = 0.0;
    };

} // namespace gucci
