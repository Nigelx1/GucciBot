#pragma once

#include <cstdint>

// GucciBot (2026-12-22): how a macro's run started.
//
// A tester's macro broke on the first attempt after the level opened and
// played on every later one. GD starts a level in two ways:
//  - Held: the level opens, a full restart (Ctrl+R, the end screen's Replay,
//    the pause menu's full restart), practice mode switched off. The camera
//    waits at the level's start until the player has crossed the first part of
//    the screen (PlayLayer::m_freezeStartCamera).
//  - Free: a death's respawn or a normal restart. The camera follows the
//    player from the first tick, from further left.
// A move locked to the camera that starts in that stretch carries its objects
// up to 225 units further on one than on the other, for the whole attempt. An
// Area trigger centered on the screen and an Advanced Follow of the camera put
// theirs elsewhere too. So a macro recorded after a death broke in the same
// place on every first attempt. Recordings now keep which one they started on
// (the GBR6 chunk STRT), and a playback starts the same way, whatever GD would
// do.
//
// Nothing here needs the game: tools/run_gbr6_tests.cpp tests it.
namespace gucci::startkind {

    enum Kind : uint8_t {
        Unknown = 0,  // a macro from before this, or another bot's: GD's own way
        Held = 1,
        Free = 2,
    };

    // What the start of a recording can be relied on for. 0: a macro from
    // before 2026-12-22, which keeps playing exactly as it did.
    //  1: each run started as on a level that just opened (nothing left over
    //     from the attempt before: GucciReplaySystem::forgetLastAttempt), and
    //     everything GD draws from its shared random state, like the random
    //     part of a spawn trigger's delay, came from the macro's seed
    //     (GucciReplaySystem::seedGdRandom) and the number of the tick, which
    //     is the same on every build (core/running_tick.hpp). A death or
    //     restart that's part of the macro keeps to that: the attempt after it
    //     has the macro's seed again, a death's frame is its tick's number + 1
    //     on every build, and a restart comes between two ticks, not halfway
    //     through one (playOwnRestart, hook_gjbasegamelayer.cpp).
    inline constexpr uint8_t kRules = 1;

    inline Kind kindFromByte(uint8_t b) {
        return b == Held || b == Free ? static_cast<Kind>(b) : Unknown;
    }

    inline char const* word(Kind k) {
        return k == Held ? "held" : k == Free ? "free" : "?";
    }

    // A macro that doesn't say how it started (made before 2026-12-22, or by
    // another bot) plays on GD's own start until its playbacks have shown
    // which one it needs: a run from the level's start that died on one kind,
    // and one that finished the level on the other. From then on its runs get
    // the kind that finished. That costs it nothing: that kind has just played
    // the whole macro, and a death on it takes the pick back.
    struct Learned {
        Kind kind = Unknown;

        // A run on `run` ended: it finished the level, or died. True when
        // `kind` changed.
        bool note(Kind run, bool finished) {
            if (run == Unknown)
                return false;
            Kind const other = run == Held ? Free : Held;
            Kind const before = kind;
            m_last[run] = finished ? Finished : Died;
            if (kind == run && !finished) {
                kind = Unknown;
                m_last[other] = NotSeen;
            } else if (finished ? m_last[other] == Died : m_last[other] == Finished) {
                kind = finished ? run : other;
            }
            return kind != before;
        }

    private:
        enum Outcome : uint8_t { NotSeen, Died, Finished };
        Outcome m_last[3] = {NotSeen, NotSeen, NotSeen};
    };

} // namespace gucci::startkind
