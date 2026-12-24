// A macro's TPS change and the ticks of a drawn frame (src/core/tick_plan.hpp). Offline, no Geode:
//   run_tests.bat builds and runs it.

#include "core/tick_plan.hpp"

#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace gucci;
using tickplan::Change;

static int g_fails = 0;
static int g_checks = 0;

static void check(bool ok, char const* what) {
    g_checks++;
    if (!ok) {
        g_fails++;
        std::printf("FAIL: %s\n", what);
    }
}

static bool near(double a, double b, double eps = 1e-9) {
    return std::fabs(a - b) <= eps;
}

// The actions of a macro from `index` on, as the replay hands them out.
struct Macro {
    std::vector<gb::Action> acts;
    size_t index = 0;

    void tps(uint32_t f, double v) { acts.push_back({f, gb::ActionType::TPS, false, false, v}); }
    void click(uint32_t f, bool down) { acts.push_back({f, gb::ActionType::Jump, down, false, 0.0}); }
    void restart(uint32_t f) { acts.push_back({f, gb::ActionType::Restart, false, false, 0.0}); }

    std::optional<Change> in(uint32_t next, uint32_t from, uint32_t last) const {
        return tickplan::firstChange(next, from, last, [this](size_t i) -> gb::Action const* {
            return index + i < acts.size() ? &acts[index + i] : nullptr;
        });
    }
};

static tickplan::Ticks fit(Macro const& m, double time, int atMost, uint32_t next, int ran, double tick, double tps,
                           bool goOn) {
    return tickplan::fit(time, atMost, next, ran, tick, tps, goOn,
                         [&](uint32_t from, uint32_t last) { return m.in(next, from, last); });
}

static void testFirstChange() {
    Macro m;
    m.click(10, true);
    m.tps(12, 120.0);
    m.click(12, false);
    m.restart(14);
    m.tps(15, 60.0);
    m.tps(15, 480.0);
    m.tps(15, 0.0);
    m.click(20, true);
    m.tps(21, 240.0);
    check(!m.in(10, 10, 11), "no change on the ticks before it");
    auto c = m.in(10, 10, 12);
    check(c && c->tick == 12 && c->tps == 120.0, "a change on the last tick asked about");
    c = m.in(10, 10, 100);
    check(c && c->tick == 12, "the first of several");
    c = m.in(10, 13, 100);
    check(c && c->tick == 15 && c->tps == 480.0, "from a later tick on: of two on one tick the last, and no rate of 0");
    check(!m.in(10, 13, 14), "none between two");
    c = m.in(10, 16, 100);
    check(c && c->tick == 21, "past the clicks after it");
    check(!m.in(10, 22, 100), "none after the last");
    check(!m.in(10, 13, 12), "no ticks, no change");

    // What was handed over already doesn't count (the macro's own restart is
    // next; the frames go on after it).
    m.index = 2;
    c = m.in(12, 12, 100);
    check(c && c->tick == 15, "a change handed over is behind the index");

    // Playback waits for good on an action whose frame is gone.
    m.index = 0;
    check(!m.in(11, 11, 100), "nothing past an action on a frame already gone");
    Macro back;
    back.click(30, true);
    back.click(28, false);
    back.tps(31, 120.0);
    check(!back.in(29, 29, 100), "nor past one that goes back");
}

static void testFit() {
    double const T240 = 1.0 / 240.0;
    Macro none;
    auto t = fit(none, 4 * T240, 100, 50, 0, T240, 240.0, true);
    check(t.count == 4 && near(t.time, 4 * T240), "no change: whole ticks");
    t = fit(none, 4.9 * T240, 100, 50, 0, T240, 240.0, true);
    check(t.count == 4, "no change: the rest waits");
    t = fit(none, 4 * T240, 3, 50, 0, T240, 240.0, true);
    check(t.count == 3 && near(t.time, 3 * T240), "no change: the cap");

    // Ticks 50 and 51 at 240, then 120: two short ones and one long one in 4/240 s.
    Macro slower;
    slower.tps(52, 120.0);
    t = fit(slower, 4 * T240, 100, 50, 0, T240, 240.0, true);
    check(t.count == 3 && near(t.time, 4 * T240), "240 to 120 on the third tick");
    t = fit(slower, 3 * T240, 100, 50, 0, T240, 240.0, true);
    check(t.count == 2 && near(t.time, 2 * T240), "a long tick that doesn't fit waits");
    t = fit(slower, 4 * T240, 100, 50, 0, T240, 240.0, false);
    check(t.count == 2 && near(t.time, 2 * T240), "one length only: it ends before the change");
    t = fit(slower, 4 * T240, 2, 50, 0, T240, 240.0, true);
    check(t.count == 2, "the cap before the change");

    // On the next tick itself: all of them at the new length, in either mode.
    t = fit(slower, 4 * T240, 100, 52, 0, T240, 240.0, true);
    check(t.count == 2 && near(t.time, 4 * T240), "a change on the next tick");
    t = fit(slower, 4 * T240, 100, 52, 0, T240, 240.0, false);
    check(t.count == 2 && near(t.time, 4 * T240), "a change on the next tick, one length only");
    t = fit(slower, 1 * T240, 100, 52, 0, T240, 240.0, true);
    check(t.count == 0 && t.time == 0.0, "the next tick is too long for what there is");

    // On the tick after those that fit: a shorter one still does.
    Macro faster;
    faster.tps(51, 480.0);
    t = fit(faster, 1.5 * T240, 100, 50, 0, T240, 240.0, true);
    check(t.count == 2 && near(t.time, 1.5 * T240), "a shorter tick fills the rest");

    // Neighbors, and a third change right after.
    Macro many;
    many.tps(51, 120.0);
    many.tps(52, 480.0);
    many.tps(53, 240.0);
    t = fit(many, (1 + 2 + 0.5 + 1) * T240, 100, 50, 0, T240, 240.0, true);
    check(t.count == 4 && near(t.time, 4.5 * T240), "changes on three ticks in a row");
    t = fit(many, 10 * T240, 100, 51, 0, T240, 240.0, false);
    check(t.count == 1 && near(t.time, 2 * T240), "one length only, between two neighbors");

    // Counted again after two ticks ran (a render's count after every tick).
    t = fit(slower, 4 * T240, 100, 52, 2, T240, 240.0, true);
    check(t.count == 3 && near(t.time, 4 * T240), "again after two ticks: the same three");
    t = fit(slower, 4 * T240, 100, 51, 1, T240, 240.0, true);
    check(t.count == 3 && near(t.time, 4 * T240), "again after one tick: the same three");

    // A float's last bit doesn't cost a tick.
    float const frame = 1.0f / 60.0f, tick = 1.0f / 240.0f;
    t = fit(slower, frame, 100, 52, 0, tick, 240.0, true);
    check(t.count == 2, "1/60 s is two ticks of 1/120 s in floats too");
}

// Drawn frames of any length over a macro with changes at random: every tick runs once, at its own rate, and what
// ran plus what waits is what passed.
static void testRuns() {
    std::mt19937 rng(20261222);
    double const rates[] = {60, 120, 144, 240, 360, 480, 1000};
    int badTime = 0, badWait = 0, badCount = 0;
    for (int run = 0; run < 400; run++) {
        bool const goOn = run % 2 == 0;
        Macro m;
        uint32_t f = 1 + rng() % 40;
        for (int i = 0; i < 60; i++) {
            m.tps(f, rates[rng() % 7]);
            f += rng() % (run % 3 == 0 ? 4 : 60);
        }
        // The rate of each tick by the macro: the last change on or before it.
        auto const rateOf = [&](uint32_t tick) {
            double r = 240.0;
            for (auto const& a : m.acts)
                if (a.m_frame <= tick)
                    r = a.m_tps;
            return r;
        };
        double tps = 240.0, waiting = 0.0, passed = 0.0, ranTime = 0.0;
        uint32_t next = 1;
        for (int frame = 0; frame < 300 && next < f + 50; frame++) {
            double const dt = 0.0005 + (rng() % 30000) / 1e6;
            passed += dt;
            double const time = dt + waiting;
            auto const t = fit(m, time, 100000, next, 0, 1.0 / tps, tps, goOn);
            waiting = time - t.time;
            double length = 0.0;
            for (int i = 0; i < t.count; i++) {
                double const r = rateOf(next);
                if (!goOn && i > 0 && r != tps)
                    badCount++;  // ticks of two lengths in one update
                tps = r;
                length += 1.0 / tps;
                while (m.index < m.acts.size() && m.acts[m.index].m_frame == next)
                    m.index++;
                next++;
            }
            ranTime += length;
            badTime += !near(length, t.time, 1e-9) || !near(ranTime + waiting, passed, 1e-7);
            // What waits is less than the next tick, unless this frame had to end before a change.
            double const nextLength = 1.0 / rateOf(next);
            bool const before = !goOn && m.in(next, next, next);
            badWait += waiting < -1e-8 || (!before && waiting >= nextLength + 1e-8);
        }
    }
    check(badTime == 0, "what ran plus what waits is what passed, and every tick is counted at its own length");
    check(badWait == 0, "no more waits than less than a tick");
    check(badCount == 0, "one length only: never two in one update");
}

int main() {
    testFirstChange();
    testFit();
    testRuns();
    std::printf("%d checks, %d failed\n", g_checks, g_fails);
    std::printf(g_fails ? "TICK PLAN TESTS FAILED\n" : "All tick plan tests passed\n");
    return g_fails ? 1 : 0;
}
