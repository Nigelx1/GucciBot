#pragma once

// GucciBot (2026-12-29): clicking the way a finger can, for both Pathfinder
// engines: at most so many clicks in any one second, and no press or pause
// shorter than the shortest click. A change that comes too early waits until
// it's allowed, so whatever they think of can be clicked by a person.
//
// No game code in here: tools/run_ai_net_tests.cpp checks it offline.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gucci::clicks {

    struct Rules {
        int most = 0;    // clicks in any one second (0: as many as it likes)
        int second = 0;  // a second, in ticks
        int least = 0;   // the shortest press or pause, in ticks (0 or 1: any)

        Rules() = default;
        Rules(int perSecond, double shortestMs, double tps)
            : most(std::max(0, perSecond)), second(std::max(1, (int)std::ceil(tps - 1e-6))),
              least((int)std::ceil(std::max(0.0, shortestMs) * tps / 1000.0 - 1e-6)) {}

        bool on() const { return most > 0 || least > 1; }
    };

    // How many ticks a change has to wait after the n ticks before it (0: it
    // may come on the next one). `at(i)` is the button on tick i of them;
    // before the first one it was as on the first.
    template <class At>
    int wait(Rules const& r, size_t n, At&& at) {
        if (n == 0 || !r.on()) return 0;
        bool const now = at(n - 1);
        int out = 0;
        size_t same = 1;  // for how long it has been like this
        while (same < n && same < (size_t)std::max(0, r.least) && at(n - 1 - same) == now) same++;
        if (same < n && (int)same < r.least) out = r.least - (int)same;
        if (now || r.most <= 0) return out;  // letting go is only ever too early
        int clicks = 0;
        for (size_t back = 1; back <= n && back < (size_t)r.second; back++) {
            size_t const i = n - back;
            if (at(i) && (i == 0 || !at(i - 1)) && ++clicks >= r.most) return std::max(out, r.second - (int)back);
        }
        return out;
    }

    template <class At>
    bool mayChange(Rules const& r, size_t n, At&& at) {
        return wait(r, n, at) == 0;
    }

    // `script` as a finger could play it after `before` (each tick's button).
    // In: presses and the button after them, a tick at a time. A tap within
    // one tick is a press that ends as soon as it may.
    template <class Tick, class At>
    void byHand(Rules const& r, size_t n, At&& at, bool held, std::vector<Tick>& script) {
        if (!r.on()) return;
        std::vector<uint8_t> is(script.size());
        auto const both = [&](size_t i) { return i < n ? (bool)at(i) : is[i - n] != 0; };
        for (size_t i = 0; i < script.size(); i++) {
            bool const want = script[i].held || script[i].presses > 0;
            bool const now = want != held && mayChange(r, n + i, both) ? want : held;
            script[i].presses = now && !held ? 1 : 0;
            script[i].held = now;
            is[i] = now ? 1 : 0;
            held = now;
        }
    }

    // How many ticks of `script` keep to the rules: all of them after byHand().
    template <class Tick, class At>
    size_t legal(Rules const& r, size_t n, At&& at, bool held, Tick const* script, size_t count) {
        if (!r.on()) return count;
        auto const both = [&](size_t i) { return i < n ? (bool)at(i) : (bool)script[i - n].held; };
        for (size_t i = 0; i < count; i++) {
            Tick const& t = script[i];
            if (t.presses > 1 || (t.presses == 1 && (held || !t.held))) return i;
            if (t.held != held && !mayChange(r, n + i, both)) return i;
            held = t.held;
        }
        return count;
    }

} // namespace gucci::clicks
