// The time GD's animations get while Frame extrapolation is on
// (src/core/drawn_time.hpp), outside the game. Run by run_tests.bat.
//
// Frames are drawn the way the updater runs them (engine_updater.cpp's
// calculateSteps): each adds its level time to what waits, whole ticks run,
// the rest waits. What the animations were given is held against the level.
#include "core/drawn_time.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

static int fails = 0;
#define CHECK(c)                                             \
    do {                                                     \
        if (!(c)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #c); \
            fails++;                                         \
        }                                                    \
    } while (0)

// How the ticks of one drawn frame reach GD.
enum class Engine {
    LockDelta,      // an update per tick, none on a frame without one
    OneUpdate,      // Lock delta off, Windows: every tick of the frame in one
    UpdatePerTick,  // Lock delta off, phones, Mac and GD 2.2091
};

struct Game {
    Engine engine;
    double tick;
    double waiting = 0.0;
    double ran = 0.0;    // level time of every tick so far
    double given = 0.0;  // what the animations got so far
    double least = 0.0;  // the smallest single time among them
    gucci::DrawnTime time;

    void give(double ticks) {
        double const dt = time.advance(ticks, engine == Engine::LockDelta ? 0.0 : waiting, tick);
        given += dt;
        least = std::min(least, dt);
    }

    // One drawn frame `level` seconds of level time after the last one, at
    // most `limit` ticks of it. Returns what the animations got in it.
    double frame(double level, int limit = 1 << 30) {
        double const before = given;
        waiting += level;
        int const steps = std::min((int)std::floor(waiting / tick), limit);
        waiting -= steps * tick;
        ran += steps * tick;
        if (engine == Engine::OneUpdate || (steps == 0 && engine != Engine::LockDelta)) {
            give(steps * tick);
        } else {
            for (int i = 0; i < steps; i++)
                give(tick);
        }
        return given - before;
    }
};

static bool near(double a, double b) {
    return std::fabs(a - b) < 1e-9;
}

int main() {
    int cases = 0;

    // Every rate, Game speed and slow motion: what the animations got is the
    // ticks that ran, and between two ticks the part of the next one too.
    {
        cases++;
        bool sums = true, forward = true, even = true;
        for (Engine engine : {Engine::LockDelta, Engine::OneUpdate, Engine::UpdatePerTick})
            for (double tps : {30.0, 60.0, 240.0, 480.0, 2000.0})
                for (double fps : {24.0, 60.0, 144.0, 240.0, 360.0})
                    for (double speed : {0.1, 0.2, 1.0, 2.0})
                        for (double warp : {0.25, 1.0, 2.0}) {
                            // Slow motion shortens a tick's level time, a
                            // fast-forward runs more of them.
                            Game g{engine, std::min(warp, 1.0) / tps};
                            double const level = speed * warp / fps;
                            for (int i = 0; i < 500; i++) {
                                double const got = g.frame(level);
                                bool const lock = engine == Engine::LockDelta;
                                sums &= near(g.given, g.ran + (lock ? 0.0 : g.waiting));
                                // As smooth as the frames are drawn.
                                even &= lock || near(got, level);
                            }
                            forward &= g.least >= 0.0;
                        }
        CHECK(sums);
        CHECK(even);
        CHECK(forward);
    }
    // Uneven frames, 0 to 33 ms, at 2,000 TPS with Lock delta: each update
    // gets its own tick and nothing of the frame's length.
    {
        cases++;
        Game g{Engine::LockDelta, 1.0 / 2000.0};
        bool sums = true;
        for (int i = 0; i < 2000; i++) {
            g.frame(0.2 * (i * 7919 % 34) / 1000.0);
            sums &= near(g.given, g.ran);
        }
        CHECK(sums);
    }
    // The waiting time is dropped (a pause, a respawn): the animations never
    // go back, and the next ticks first catch up with them.
    {
        cases++;
        Game g{Engine::OneUpdate, 1.0 / 60.0};
        g.frame(0.9 / 60.0);
        CHECK(near(g.given, 0.9 / 60.0));
        g.waiting = 0.0;
        CHECK(g.frame(0.0) == 0.0);
        CHECK(near(g.frame(1.0 / 60.0), 0.1 / 60.0));
        CHECK(near(g.given, g.ran));
        CHECK(g.least == 0.0);
    }
    // A game that can't keep up: more than a tick waits, and the animations
    // are drawn one tick ahead at most.
    {
        cases++;
        Game g{Engine::OneUpdate, 1.0 / 2000.0};
        for (int i = 0; i < 100; i++)
            g.frame(1.0 / 20.0, 10);
        CHECK(near(g.given, 1000.0 / 2000.0 + 1.0 / 2000.0));
    }
    // The TPS goes up while the last frame was drawn ahead by nearly a long
    // tick: they stand still until the shorter ticks are past it.
    {
        cases++;
        Game g{Engine::UpdatePerTick, 1.0 / 30.0};
        g.frame(0.9 / 30.0);
        g.tick = 1.0 / 2000.0;
        g.waiting = 0.0;
        CHECK(g.frame(0.5 / 30.0) == 0.0);
        g.frame(0.5 / 30.0);
        CHECK(near(g.given, g.ran + g.waiting));
        CHECK(g.least == 0.0);
    }
    // A new attempt starts over: nothing of the last one is held back.
    {
        cases++;
        Game g{Engine::OneUpdate, 1.0 / 60.0};
        g.frame(0.5 / 60.0);
        g.time = {};
        g.waiting = 0.0;
        CHECK(near(g.frame(1.0 / 60.0), 1.0 / 60.0));
    }

    std::printf(fails ? "drawn time: %d case(s), %d FAILED\n" : "drawn time: %d cases, all passed\n", cases, fails);
    return fails ? 1 : 0;
}
