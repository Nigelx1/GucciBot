// The middle path's decisions (src/analysis/ac/middle_scan.hpp): which timings
// of an input work, found with as few tests as it takes, and the order its
// places are tried in.

#include "analysis/ac/middle_scan.hpp"

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace gucci::middle;

static int g_bad = 0;
static void check(bool ok, std::string const& what) {
    if (!ok) {
        g_bad++;
        std::printf("FAIL %s\n", what.c_str());
    }
}

struct Got {
    bool found = false;
    int64_t low = 0, high = 0;
    std::vector<int64_t> asked;
};
static Got run(int64_t from, int64_t to, std::function<bool(int64_t)> works, int64_t enough = 0) {
    Scan scan;
    scan.begin(from, to, enough);
    Got g;
    int64_t s = 0;
    while (scan.next(s) && g.asked.size() < 1000) {
        g.asked.push_back(s);
        scan.result(works(s));
    }
    g.found = scan.found();
    g.low = scan.low();
    g.high = scan.high();
    return g;
}
static bool twice(std::vector<int64_t> v) {
    std::sort(v.begin(), v.end());
    return std::adjacent_find(v.begin(), v.end()) != v.end();
}

int main() {
    // A plain window around the macro's own timing.
    auto g = run(-14, 14, [](int64_t s) { return s >= -2 && s <= 6; });
    check(g.found && g.low == -2 && g.high == 6, "the window around its own timing");
    check(g.asked.size() == 11, "one test a timing, and one past each edge");
    check(!twice(g.asked), "no timing is tested twice");
    // With gaps: the run its own timing is in.
    g = run(-14, 14, [](int64_t s) { return (s >= -1 && s <= 3) || s >= 5 || s <= -4; });
    check(g.found && g.low == -1 && g.high == 3, "a window with gaps: its own run");
    // Its own timing doesn't work any more: the nearest one that does, and the run around it.
    g = run(-14, 14, [](int64_t s) { return s >= 3 && s <= 9; });
    check(g.found && g.low == 3 && g.high == 9 && !twice(g.asked), "moved to later");
    g = run(-14, 14, [](int64_t s) { return s >= -8 && s <= -4; });
    check(g.found && g.low == -8 && g.high == -4 && !twice(g.asked), "moved to earlier");
    g = run(-14, 14, [](int64_t s) { return s == 5 || s == -5; });
    check(g.found && g.low == -5 && g.high == -5, "as near on both sides: the earlier one");
    // Nothing works, everything works, and a side with no room.
    g = run(-3, 4, [](int64_t) { return false; });
    check(!g.found && g.asked.size() == 8, "nothing works: every timing was tried");
    g = run(-3, 4, [](int64_t) { return true; });
    check(g.found && g.low == -3 && g.high == 4 && g.asked.size() == 8, "everything works: up to the limits");
    g = run(0, 0, [](int64_t) { return true; });
    check(g.found && g.low == 0 && g.high == 0 && g.asked.size() == 1, "no room at all");
    g = run(2, -5, [](int64_t) { return true; });
    check(!g.found && g.asked.empty(), "no room between the ones around it");
    // The one before it went past its own timing.
    g = run(4, 14, [](int64_t s) { return s <= 9; });
    check(g.found && g.low == 4 && g.high == 9 && g.asked.front() == 4 && !twice(g.asked), "only later timings: the nearest first");
    g = run(-14, -3, [](int64_t s) { return s >= -9 && s <= -5; });
    check(g.found && g.low == -9 && g.high == -5 && g.asked.front() == -3 && !twice(g.asked), "only earlier ones");
    // Only whether one works.
    g = run(-14, 14, [](int64_t s) { return s >= -1; }, 1);
    check(g.found && g.asked.size() == 1, "one is enough: the first that works ends it");
    g = run(-14, 14, [](int64_t s) { return s == 2; }, 1);
    check(g.found && g.low == 2 && g.asked == std::vector<int64_t>({0, -1, 1, -2, 2}), "nearest first, the earlier one first");

    g = run(-14, 14, [](int64_t s) { return s >= -9; }, 6);
    check(g.found && g.high - g.low + 1 == 6 && g.asked.size() == 6, "wide enough ends it");
    g = run(-14, 14, [](int64_t s) { return s >= -2 && s <= 1; }, 6);
    check(g.found && g.low == -2 && g.high == 1 && g.asked.size() == 6, "a narrower one is known whole");
    {
        // What's known stays known when the whole run is asked for after all.
        Scan scan;
        scan.begin(-14, 14, 3);
        int64_t s = 0;
        int asked = 0;
        auto const go = [&] {
            while (scan.next(s) && asked < 100) {
                asked++;
                scan.result(s >= -5 && s <= 8);
            }
        };
        go();
        check(asked == 3 && scan.high() - scan.low() + 1 == 3, "three wide");
        scan.whole();
        go();
        check(scan.low() == -5 && scan.high() == 8 && asked == 16, "and then all of it, with no timing tested twice");
    }

    // How often a click lands, and how wide a run is hit nearly always.
    check(std::abs(lands(2.4, 0, 10, 5) - 0.978) < 0.002 && std::abs(lands(2.4, 0, 0, 0) - 0.165) < 0.002, "how often it lands");
    check(std::abs(lands(2.4, 0, 10, 0) - 0.583) < 0.002, "aimed at its edge: about every other time");
    check(sureWidth(2.4) == 12 && sureWidth(4.8) == 24 && sureWidth(0.3) == 2, "wide enough");

    // Which place it gets, going by the window the next input has from there.
    auto const choose = [](int64_t low, int64_t high, std::function<std::pair<int64_t, int64_t>(int64_t)> after,
                           int* looks = nullptr, std::vector<int64_t>* order = nullptr) {
        Choice c;
        c.begin(low, high, 2.4);
        int64_t p = 0;
        int n = 0;
        std::vector<int64_t> asked;
        while (n < 500 && c.next(p)) {
            n++;
            asked.push_back(p);
            check(p >= low && p <= high, "inside the run");
            auto const [a, b] = after(p);
            c.result(a <= b, a, b);
        }
        check(!twice(asked), "no place is looked at twice");
        if (looks) *looks = n;
        if (order) *order = c.order();
        return c.found() ? c.best() : int64_t{999};
    };
    int looks = 0;
    using Run = std::pair<int64_t, int64_t>;
    check(choose(-4, 10, [](int64_t) { return Run{0, 20}; }, &looks) == 3 && looks == 1, "the next one has room: the middle, at once");
    // The later this one is, the less room the next one has: earlier, but not at the edge.
    int64_t got = choose(-10, 10, [](int64_t p) { return Run{0, 3 - p}; }, &looks);
    check(got <= -4 && got >= -7 && looks <= 10, "a wide window makes room for the next one");
    got = choose(-2, 2, [](int64_t p) { return Run{0, 3 - p}; });
    check(got == -1 || got == 0, "a narrow one stays about in its middle");
    check(choose(-10, 10, [](int64_t p) { return p == 7 ? Run{0, 4} : Run{1, 0}; }) == 7, "the only place with a way on is found");
    check(choose(-3, 3, [](int64_t) { return Run{1, 0}; }, &looks) == 999 && looks == 7, "no way on from any: every place was tried");
    // The macro's own timing (0) is among the first, also when it's near an edge.
    got = choose(-1, 21, [](int64_t p) { return p == 0 ? Run{0, 30} : Run{0, 0}; });
    check(got == 0, "the macro's own timing is looked at");
    std::vector<int64_t> order;
    got = choose(-8, 8, [](int64_t p) { return p >= 0 ? Run{0, p} : Run{1, 0}; }, &looks, &order);
    check(got > 0 && order.front() == got && !twice(order), "the best one is the first in the order");
    for (int64_t low = -14; low <= 3; low += 3)
        for (int64_t high = low; high <= 14; high += 2)
            for (int64_t need = -14; need <= 14; need += 4) {
                // Against looking at every place.
                auto const after = [&](int64_t p) { return p < need ? Run{1, 0} : Run{0, std::min<int64_t>((p - need) * 2, 28)}; };
                double best = 0.0;
                auto const worth = [&](int64_t p) {
                    auto const [a, b] = after(p);
                    return a > b ? 0.0 : lands(2.4, low, high, static_cast<double>(p)) * lands(2.4, a, b, (a + b) / 2.0);
                };
                for (int64_t p = low; p <= high; p++) best = std::max(best, worth(p));
                int64_t const c = choose(low, high, after, &looks);
                check(best <= 0.0 ? c == 999 : (c != 999 && worth(c) > best * 0.93), "as good as the best place, or nearly");
            }

    // The places, best first.
    check(places(-2, 6) == std::vector<int64_t>({2, 1, 3, 0, 4, -1, 5, -2, 6}), "the middle, then outward");
    check(places(-6, 2) == std::vector<int64_t>({-2, -1, -3, 0, -4, 1, -5, 2, -6}), "the same earlier");
    check(places(0, 3) == std::vector<int64_t>({1, 2, 0, 3}), "two middles: the one nearer its own timing");
    check(places(-3, 0) == std::vector<int64_t>({-1, -2, 0, -3}), "and earlier");
    check(places(0, 0) == std::vector<int64_t>({0}), "a one-tick window stays");
    check(places(4, 4) == std::vector<int64_t>({4}), "or goes to the only one there is");
    check(places(-3, 3).front() == 0, "in the middle already");
    for (int64_t low = -9; low <= 9; low++)
        for (int64_t high = low; high <= 9; high++) {
            auto const p = places(low, high);
            check(static_cast<int64_t>(p.size()) == high - low + 1 && !twice(p), "every place once");
        }

    std::printf(g_bad ? "%d middle path check(s) failed\n" : "middle path: all checks pass\n", g_bad);
    return g_bad ? 1 : 0;
}
