#pragma once

// Safe mode's rules about one attempt, as plain yes/no questions so they can be
// tested without the game (tools/run_run_rules_tests.cpp). hacks/safemode.cpp
// asks them.

namespace gucci::safemode::rules {

    // A drawn frame on which no tick of the level ran: does the attempt get its
    // cheat mark? While frame advance holds the level, any cheat that is on
    // marks it, frame advance itself first of all: the player gets the time to
    // look. In GD's pause menu only what is drawn over the level there does. A
    // speed or noclip set there and put back was never part of the attempt.
    inline bool marksWithoutATick(bool inPauseMenu, bool cheating, bool drawn) {
        return inPauseMenu ? drawn : cheating;
    }

    // Is the run being played kept from counting? `always`: the Safe mode
    // switch and what works like it. `marked`: a cheat was on in this attempt.
    inline bool runHeld(bool always, bool autoSafe, bool marked, bool cheating) {
        return always || (autoSafe && (marked || cheating));
    }

    // Is the attempt a reset starts kept from being counted as one? GD counts it
    // inside its reset, where the mark is still the last attempt's. Back at a
    // checkpoint it is the same attempt and the mark holds; from the start only
    // what is on now does.
    inline bool newAttemptHeld(bool always, bool autoSafe, bool backAtCheckpoint, bool marked, bool cheating) {
        return runHeld(always, autoSafe, backAtCheckpoint && marked, cheating);
    }

}  // namespace gucci::safemode::rules
