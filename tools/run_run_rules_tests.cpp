// Offline tests for safe mode's rules about one attempt (src/hacks/run_rules.hpp).

#include "hacks/run_rules.hpp"

#include <cstdio>

using namespace gucci::safemode::rules;

namespace {
    int g_failed = 0;

    void check(char const* what, bool ok) {
        std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
        g_failed += !ok;
    }

    // An attempt, one drawn frame after another, as the game marks it: a frame
    // with a tick by what is on (PlayLayer::postUpdate), one without by the rule.
    struct Attempt {
        bool marked = false;
        void tick(bool cheating) {
            marked = marked || cheating;
        }
        void held(bool cheating) {
            marked = marked || marksWithoutATick(false, cheating, false);
        }
        void paused(bool cheating, bool drawn) {
            marked = marked || marksWithoutATick(true, cheating, drawn);
        }
    };
}  // namespace

int main() {
    std::printf("Safe mode's rules about one attempt\n");
    {
        Attempt a;
        a.tick(false);
        a.held(true);  // frame advance on, no step
        a.tick(false);
        check("frame advance on and off without a step marks the attempt", a.marked);
    }
    {
        Attempt a;
        a.tick(false);
        a.paused(true, true);  // the path preview looked at in the pause menu
        a.paused(false, false);
        a.tick(false);
        check("a preview looked at only in the pause menu marks it", a.marked);
    }
    {
        Attempt a;
        a.tick(false);
        a.paused(true, false);  // a speed set there and put back
        a.paused(false, false);
        a.tick(false);
        check("a speed set in the pause menu and put back doesn't", !a.marked);
        a.paused(true, false);  // ... and left on
        a.tick(true);
        check("... left on, the first tick marks it", a.marked);
    }
    {
        Attempt a;
        a.tick(false);
        a.held(false);
        a.paused(false, false);
        check("nothing on: no mark", !a.marked);
    }
    std::printf(g_failed ? "%d FAILED\n" : "All run rules tests passed\n", g_failed);
    return g_failed ? 1 : 0;
}
