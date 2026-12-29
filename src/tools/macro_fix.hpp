#pragma once

// GucciBot (2026-12-29): small changes to a macro's clicks around the spot it
// dies at, the smallest and nearest first. ai/fixer.cpp plays each one in the
// copies of the player and keeps what gets furthest.
//
// No game code in here: tools/run_ai_net_tests.cpp checks it offline.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace gucci::fix {

    // A press or a release, on a tick counted from the level's start.
    struct Event {
        int tick = 0;
        int was = 0;  // where the macro had it
        bool down = false;
        bool added = false;  // a click the macro didn't have
        bool operator==(Event const&) const = default;
    };
    using Events = std::vector<Event>;

    inline int moved(Event const& e) { return std::abs(e.tick - e.was); }

    // Moves event i (and with it the next `more`) by `by` ticks. False, and
    // nothing changed, when that would put it before the start or past a
    // neighbor.
    inline bool shift(Events& v, size_t i, size_t more, int by) {
        size_t const last = std::min(v.size() - 1, i + more);
        if (v[i].tick + by < (i ? v[i - 1].tick : 0)) return false;
        if (last + 1 < v.size() && v[last].tick + by > v[last + 1].tick) return false;
        for (size_t k = i; k <= last; k++) v[k].tick += by;
        return true;
    }

    // What the button does on tick t: the presses in it and how it ends up.
    // `next` is the first event not played yet.
    inline void play(Events const& v, size_t& next, int t, uint8_t& presses, bool& held) {
        presses = 0;
        for (; next < v.size() && v[next].tick <= t; next++) {
            if (v[next].down && presses < 255) presses++;
            held = v[next].down;
        }
    }

    // One change after the other for a macro that dies on tick `death`: every
    // single press, release and click moved by a tick, then by two and so on,
    // the nearest to the death first; after that mixes of a few at once, drawn
    // at random, further back and by more the longer it takes, now and then
    // with a click left out or a new one.
    class Tries {
    public:
        Tries() = default;
        Tries(Events events, int death, double tps, uint64_t seed)
            : m_events(std::move(events)), m_death(death), m_second(std::max(1.0, tps)), m_rng(seed * 2 + 1) {
            m_step = std::max(1, (int)std::lround(tps / 240.0));
            for (size_t i = m_events.size(); i-- > 0;) {
                if (m_events[i].tick > death) continue;
                if (m_events[i].tick < death - (int)(kNear * m_second)) break;
                m_near.push_back(i);
            }
        }

        int count() const { return m_count; }
        // The single moves are through.
        bool random() const { return m_size > kFar || m_near.empty(); }

        // The next one, and the first tick it differs on.
        Events next(int& first) {
            m_count++;
            while (!random()) {
                size_t const at = m_at;
                int const kind = m_kind;
                advance();
                Events v = m_events;
                size_t const i = m_near[at];
                size_t const more = kind >= 2 ? 1 : 0;
                if (more && (!v[i].down || i + 1 >= v.size())) continue;
                int const by = (kind & 1 ? 1 : -1) * m_sizeOf * m_step;
                int const from = v[i].tick;
                if (!shift(v, i, more, by)) continue;
                first = std::min(from, from + by);
                return v;
            }
            return mixed(first);
        }

    private:
        static constexpr double kNear = 1.5;  // seconds before the death the single moves look at
        static constexpr int kFar = 6;        // and the most ticks they move by (at 240 TPS)

        void advance() {
            m_sizeOf = m_size;
            if (++m_kind < 4) return;
            m_kind = 0;
            if (++m_at < m_near.size()) return;
            m_at = 0;
            m_size++;
        }

        double draw() {  // splitmix64
            m_rng += 0x9E3779B97F4A7C15ull;
            uint64_t z = m_rng;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
            return (double)((z ^ (z >> 31)) >> 11) * (1.0 / 9007199254740992.0);
        }

        Events mixed(int& first) {
            int const n = ++m_mixes;
            double const seconds = std::min(6.0, kNear + n / 400.0);
            int const reach = std::min(24, 3 + n / 80);
            for (int guard = 0; guard < 64; guard++) {
                Events v = m_events;
                first = m_death;
                int changes = 1;
                while (changes < 5 && draw() < 0.45) changes++;
                for (int c = 0; c < changes; c++) {
                    std::vector<size_t> around;
                    for (size_t i = v.size(); i-- > 0 && v[i].tick >= m_death - (int)(seconds * m_second);)
                        if (v[i].tick <= m_death) around.push_back(i);
                    double const what = draw();
                    if (around.empty() || (n > 200 && what < 0.06)) {  // a click more
                        int const back = 1 + (int)(draw() * std::min(seconds, 2.0) * m_second);
                        int const at = std::max(0, m_death - back);
                        int const hold = 1 + (int)(draw() * draw() * 0.25 * m_second);
                        bool down = false;
                        size_t to = 0;
                        for (; to < v.size() && v[to].tick <= at; to++) down = v[to].down;
                        if (down || (to < v.size() && v[to].tick <= at + hold)) continue;
                        v.insert(v.begin() + (std::ptrdiff_t)to,
                                 {Event{at, at, true, true}, Event{at + hold, at + hold, false, true}});
                        first = std::min(first, at);
                        continue;
                    }
                    double const u = draw();
                    size_t const i = around[std::min(around.size() - 1, (size_t)(u * std::sqrt(u) * (double)around.size()))];
                    if (n > 200 && what < 0.12 && v[i].down) {  // a click less
                        if (i + 1 >= v.size() || v[i + 1].down) continue;
                        first = std::min(first, v[i].tick);
                        v.erase(v.begin() + (std::ptrdiff_t)i, v.begin() + (std::ptrdiff_t)i + 2);
                        continue;
                    }
                    int const by = (draw() < 0.5 ? -1 : 1) * (1 + (int)(draw() * draw() * reach)) * m_step;
                    int const from = v[i].tick;
                    if (shift(v, i, v[i].down && draw() < 0.5 ? 1 : 0, by)) first = std::min({first, from, from + by});
                }
                if (!(v == m_events)) return v;
            }
            return m_events;
        }

        Events m_events;
        int m_death = 0;
        double m_second = 240.0;
        int m_step = 1;  // the smallest move, in ticks: 1/240 s, or one tick when that's longer
        std::vector<size_t> m_near;
        size_t m_at = 0;
        int m_kind = 0, m_size = 1, m_sizeOf = 1;
        int m_count = 0, m_mixes = 0;
        uint64_t m_rng = 1;
    };

} // namespace gucci::fix
