#pragma once

#include <cstdint>

// GucciBot (2026-12-22): the number of the tick GD is in, the same in every
// build. The plain Random trigger's pick is made from it
// (hook_randtriggergameobject.cpp).
//
// getFrame() can't be that number: the Windows engine counts a tick once all
// of it has run, the others in the middle of it, from the processCommands hook
// (engine_updater.cpp). A trigger the player reaches fires after that, so it
// read one more there than on Windows, and a macro recorded on one took other
// picks on the other.
//
// A tick of GD's, 2.2081 and 2.2091 alike: its clock (m_totalTime) moves on,
// the delayed spawns fire, then processCommands, the moves, the collisions and
// the triggers the player has reached. So the number is noted when
// processCommands begins, before any build has counted the tick, and holds for
// as long as the clock stands still. Once the clock has moved, the next tick
// is running, and no build has counted that one yet either.
//
// Nothing here needs the game: tools/run_gbr6_tests.cpp tests it.
namespace gucci {

    class RunningTick {
    public:
        // `counter` is getFrame(): as processCommands begins, and when a reset
        // is done (one from inside a tick: the rest of that tick is the new
        // attempt's first).
        void note(double clock, uint32_t counter) {
            m_clock = clock;
            m_number = counter;
        }
        // A reset begins. All through it the counter itself is right.
        void forget() {
            m_clock = -1.0;
        }
        uint32_t number(double clock, uint32_t counter) const {
            return clock == m_clock ? m_number : counter;
        }

    private:
        double m_clock = -1.0;
        uint32_t m_number = 0;
    };

} // namespace gucci
