#pragma once

// GucciBot (2026-12-25): the Death Tracker mod (elohmrow.death_tracker, by
// abb2k) and the bot's attempts. It keeps every death on a level, and writes a
// level's whole history straight over its old file. What GucciBot plays (a
// macro while safe mode holds the run, Calculate, a pathfinder) isn't the
// player's, so it shouldn't end up in there.
//
// Death Tracker has a switch for that, its "Safe Mode" setting: nothing is
// tracked while it's on. A Hold switches it on for as long as one of GD's
// calls runs and then puts it back, so its own settings file never has it.

namespace gucci {
    // A hook priority around every other mod's: Death Tracker's levelComplete
    // is at -9999, past Priority::First.
    inline constexpr int kAroundEveryMod = -10000;
} // namespace gucci

namespace gucci::deathtracker {

    class Hold {
    public:
        explicit Hold(bool on);
        ~Hold();
        Hold(Hold const&) = delete;
        Hold& operator=(Hold const&) = delete;

    private:
        bool m_held = false;
    };

} // namespace gucci::deathtracker
