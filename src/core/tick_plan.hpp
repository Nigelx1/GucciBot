#pragma once

// How many ticks a drawn frame's time comes to when the macro playing changes
// the tick rate on one of them (2026-12-22), as plain arithmetic without
// Geode, so the offline test can check it (tools/run_tickplan_tests.cpp).
//
// GucciUpdater::calculateSteps counts a drawn frame's ticks before the first
// of them runs. A TPS change in a macro belongs to one tick: that tick is the
// first at the new rate (a recording writes it that way). So the ticks before
// it are counted at the old length and the ones from it on at the new one, and
// what a drawn frame doesn't use waits for the next: no time is lost or run
// twice, whatever the rates.

#include "core/action_types.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace gucci::tickplan {

    // A rate change: `tick` (the frame its clicks are stored at) is the first
    // tick at `tps`.
    struct Change {
        uint32_t tick = 0;
        double tps = 0.0;
    };

    // The first TPS change on the ticks `from` to `last` among the actions
    // playback still has to hand over; of several on one tick the last, which
    // is the one that stays.
    //   next       the frame of the next tick to run
    //   actionAt   (i) -> the i-th of those actions, or nullptr past the last
    // Playback hands an action over on its own frame only, in their order: one
    // on a frame already gone stops it for good, and what comes after it with it.
    template <class ActionAt>
    std::optional<Change> firstChange(uint32_t next, uint32_t from, uint32_t last, ActionAt const& actionAt) {
        std::optional<Change> found;
        uint32_t reached = next;
        for (size_t i = 0; gb::Action const* const act = actionAt(i); ++i) {
            if (act->m_frame < reached || act->m_frame > (found ? found->tick : last))
                break;
            reached = act->m_frame;
            if (act->m_type == gb::ActionType::TPS && act->m_tps > 0.0 && act->m_frame >= from)
                found = Change{act->m_frame, act->m_tps};
        }
        return found;
    }

    struct Ticks {
        int count = 0;
        double time = 0.0;  // what they take, in the unit of `time` below
    };

    // The ticks that fit in `time`, `atMost` of them.
    //   next       the frame of the next tick to run
    //   ran        how many ticks of this drawn frame have run already. They
    //              count too, each at `tickTime`: `time` is the whole frame's
    //   tickTime   what one tick takes at `tps`, the rate now
    //   goOn       past a change: count on at the new rate. Without it the
    //              ticks end right before the first change after the next tick,
    //              for an update that can only run ticks of one length
    //   changeIn   (from, last) -> the first change among those ticks, or none
    template <class ChangeIn>
    Ticks fit(double time, int atMost, uint32_t next, int ran, double tickTime, double tps, bool goOn,
              ChangeIn const& changeIn) {
        Ticks out;
        double length = tickTime;
        uint32_t at = next - static_cast<uint32_t>(ran);  // the first tick not counted yet
        uint32_t from = next;                             // changes on the ticks before it are in already
        while (out.count < atMost && length > 0.0) {
            // The small extra is for a time that is a whole number of ticks
            // but for the last bit of a float.
            double const fits = std::floor((time - out.time) / length + 1e-6);
            int const n = static_cast<int>(std::clamp(fits, 0.0, static_cast<double>(atMost - out.count)));
            // One tick past those that fit too: at a higher rate it may fit.
            std::optional<Change> const change = changeIn(from, at + static_cast<uint32_t>(n));
            int const before = change ? static_cast<int>(change->tick - at) : n;
            out.count += before;
            out.time += before * length;
            if (!change || (before > 0 && !goOn))
                break;
            at = change->tick;
            from = change->tick + 1;
            length = tickTime * tps / change->tps;
        }
        return out;
    }

} // namespace gucci::tickplan
