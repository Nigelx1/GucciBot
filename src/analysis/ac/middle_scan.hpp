#pragma once
// GucciBot (2026-12-27): the middle path in Calculate. Juice's idea (11-22);
// DenisGMD asked for the same thing (12-11): go through a macro front to back,
// move every input to the middle of its window, and measure the next one from
// there, so a click isn't counted tight only because the one before it was off
// to a side.
//
// Here is what it decides without the game, so run_tests.bat checks it
// (tools/run_middle_tests.cpp). The test runs are FrameWindowAnalyzer's
// (stepMiddle).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <vector>

namespace gucci::middle {

    // Which timings of one input work: the unbroken run its own timing is in,
    // or when that one doesn't work, the run around the working one nearest to
    // it. Only the tests that takes are asked for.
    class Scan {
      public:
        // The timings to look at, in ticks from its own (0 needn't be one of
        // them; none when from is past to). `enough`: a run this wide is all
        // that's needed (0: the whole run).
        void begin(int64_t from, int64_t to, int64_t enough = 0) {
            m_from = from;
            m_to = std::max(to, from - 1);
            m_enough = enough;
            m_found = false;
            m_low = m_high = m_testing = 0;
            m_known.assign(static_cast<size_t>(m_to - m_from + 1), -1);
        }

        // The next timing to test; false when the answer is there.
        bool next(int64_t& shift) {
            if (!m_found) {
                int64_t const most = std::max(std::llabs(m_from), std::llabs(m_to));
                for (int64_t d = 0; d <= most; d++)
                    for (int64_t const s : {-d, d})
                        if (s >= m_from && s <= m_to && known(s) < 0)
                            return test(shift, s);
                return false;
            }
            if (m_enough > 0 && m_high - m_low + 1 >= m_enough)
                return false;
            if (m_low > m_from && known(m_low - 1) < 0)
                return test(shift, m_low - 1);
            if (m_high < m_to && known(m_high + 1) < 0)
                return test(shift, m_high + 1);
            return false;
        }

        // What the one next() gave did.
        void result(bool works) {
            known(m_testing) = works ? 1 : 0;
            if (!works)
                return;
            if (!m_found) {
                m_found = true;
                m_low = m_high = m_testing;
            } else if (m_testing == m_low - 1) {
                m_low = m_testing;
            } else if (m_testing == m_high + 1) {
                m_high = m_testing;
            }
        }

        // From here on the whole run, going by what's known.
        void whole() { m_enough = 0; }

        bool found() const { return m_found; }
        int64_t low() const { return m_low; }
        int64_t high() const { return m_high; }
        int64_t from() const { return m_from; }
        int64_t to() const { return m_to; }

      private:
        signed char& known(int64_t s) { return m_known[static_cast<size_t>(s - m_from)]; }
        bool test(int64_t& shift, int64_t s) {
            m_testing = shift = s;
            return true;
        }

        std::vector<signed char> m_known;  // -1 not tested, 0 dies, 1 works
        int64_t m_from = 0, m_to = 0, m_low = 0, m_high = 0, m_testing = 0, m_enough = 0;
        bool m_found = false;
    };

    // A run's timings, best first: its middle, then outward. An even run has
    // two middles, and the one nearer the input's own timing goes first.
    inline std::vector<int64_t> places(int64_t low, int64_t high) {
        std::vector<int64_t> out;
        for (int64_t s = low; s <= high; s++)
            out.push_back(s);
        std::stable_sort(out.begin(), out.end(), [&](int64_t a, int64_t b) {
            int64_t const da = std::llabs(2 * a - (low + high)), db = std::llabs(2 * b - (low + high));
            return da != db ? da < db : std::llabs(a) < std::llabs(b);
        });
        return out;
    }

    // How often a click aimed at `place` lands in the run, with clicks off by
    // `spread` ticks (a bell curve).
    inline double lands(double spread, int64_t low, int64_t high, double place) {
        double const d = std::max(spread, 1e-6) * std::sqrt(2.0);
        return 0.5 * (std::erf((static_cast<double>(high) + 0.5 - place) / d) +
                      std::erf((place - static_cast<double>(low) + 0.5) / d));
    }
    // A run as wide as this is hit practically every time.
    inline constexpr double kSure = 0.985;
    inline int64_t sureWidth(double spread) {
        int64_t w = 1;
        while (w < 1000 && lands(spread, 0, w - 1, (w - 1) / 2.0) < kSure)
            w++;
        return w;
    }

    // Which place in its run an input gets: where it and the one after it both
    // land most often. In a wide window there's room to make the next one
    // easier, in a narrow one only its middle will do. The middle is looked at
    // first, then the macro's own timing, then on from the best one in smaller
    // and smaller steps.
    class Choice {
      public:
        void begin(int64_t low, int64_t high, double spread) {
            m_low = low;
            m_high = high;
            m_spread = spread;
            m_all = places(low, high);
            m_score.assign(m_all.size(), -1.0);
            m_ask.assign(1, m_all.front());
            m_first = m_all.front();
            m_ask.push_back(0);
            m_best = m_first;
            m_bestScore = 0.0;
            m_step = std::max<int64_t>(1, (high - low + 2) / 4);
            m_looks = 0;
            m_done = m_moved = false;
        }

        // The next place to look from; false when it's decided.
        bool next(int64_t& place) {
            while (!m_done) {
                while (!m_ask.empty()) {
                    int64_t const p = m_ask.front();
                    m_ask.erase(m_ask.begin());
                    // Known already, or it couldn't win if the next input were
                    // as easy as can be from there.
                    if (p < m_low || p > m_high || score(p) >= 0.0 || own(p) <= m_bestScore + kWorth)
                        continue;
                    m_asked = place = p;
                    m_looks++;
                    return true;
                }
                if (m_bestScore <= 0.0) {
                    // Nothing works so far: every place, the middle ones first.
                    for (int64_t p : m_all)
                        if (score(p) < 0.0) {
                            m_asked = place = p;
                            return true;
                        }
                    break;
                }
                if (m_looks >= kLooks)
                    break;
                if (!m_moved)
                    m_step /= 2;
                m_moved = false;
                if (m_step == 0)
                    break;
                m_ask = {m_best - m_step, m_best + m_step};
            }
            m_done = true;
            return false;
        }

        // The window the next input has from there (nothing: no way on).
        void result(bool works, int64_t nextLow, int64_t nextHigh) {
            double const after =
                works ? lands(m_spread, nextLow, nextHigh, static_cast<double>(nextLow + nextHigh) / 2.0) : 0.0;
            double const s = own(m_asked) * after;
            score(m_asked) = s;
            if (s <= m_bestScore)
                return;
            m_best = m_asked;
            m_bestScore = s;
            m_moved = true;
            if (after >= kSure && m_asked == m_first)
                m_done = true;
        }

        bool found() const { return m_bestScore > 0.0; }
        int64_t best() const { return m_best; }
        // The last result was the best one so far.
        bool led() const { return found() && m_best == m_asked; }

        // Its places for when there's no way on later: the best one, the other
        // ones that were looked at, then the rest from the middle outward. The
        // ones with no way on aren't in it.
        std::vector<int64_t> order() const {
            std::vector<std::pair<double, int64_t>> seen;
            std::vector<int64_t> rest, out;
            for (size_t i = 0; i < m_all.size(); i++)
                if (m_score[i] > 0.0)
                    seen.emplace_back(m_score[i], m_all[i]);
                else if (m_score[i] < 0.0)
                    rest.push_back(m_all[i]);
            std::stable_sort(seen.begin(), seen.end(), [](auto const& a, auto const& b) { return a.first > b.first; });
            for (auto const& [s, p] : seen)
                out.push_back(p);
            out.insert(out.end(), rest.begin(), rest.end());
            return out;
        }

      private:
        static constexpr double kWorth = 0.005;
        static constexpr int kLooks = 10;
        double own(int64_t p) const { return lands(m_spread, m_low, m_high, static_cast<double>(p)); }
        double& score(int64_t p) {
            return m_score[static_cast<size_t>(std::find(m_all.begin(), m_all.end(), p) - m_all.begin())];
        }

        std::vector<int64_t> m_all, m_ask;
        std::vector<double> m_score;  // per place in m_all; -1 not looked at, 0 no way on
        double m_spread = 1.0, m_bestScore = 0.0;
        int64_t m_low = 0, m_high = 0, m_first = 0, m_best = 0, m_asked = 0, m_step = 0;
        int m_looks = 0;
        bool m_done = false, m_moved = false;
    };

} // namespace gucci::middle
