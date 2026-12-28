#pragma once

// GucciBot (2026-12-28): a pilot that decides several ticks at once. Its
// outputs are odds over K + 1 choices for the next K ticks:
//   keep               the button stays as it is
//   flip0 .. flip<K-1> the button changes once, at that tick of the K
// so one look at the level covers K ticks and a change still lands on its
// exact tick. Everything that wants one answer a tick (the practice rules'
// doubts, the line a macro is made of) gets it from the Plan below.
//
// No game code in here: tools/run_ai_net_tests.cpp checks it offline.

#include "ai/net.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

namespace gucci::ai::window {

    inline constexpr int kMaxTicks = 8;
    inline constexpr int kMaxOutputs = kMaxTicks + 1;
    // The most a tick's logit says (a tick after the change has nothing left to decide).
    inline constexpr double kSure = 12.0;

    // How many ticks this network decides at once: K when its outputs are
    // keep, flip0 .. flip<K-1> in that order, else 0 (one tick, hold_logit).
    inline int ticksOf(net::Net const& n) {
        int const k = (int)n.outputs() - 1;
        if (k < 1 || k > kMaxTicks || n.output("keep") != 0) return 0;
        for (int i = 0; i < k; i++)
            if (n.output("flip" + std::to_string(i)) != i + 1) return 0;
        return k;
    }

    // The log of each choice's share: a softmax of z / temperature.
    inline void logShares(float const* z, int count, double temperature, double* out) {
        double top = -std::numeric_limits<double>::infinity();
        for (int i = 0; i < count; i++) {
            out[i] = (double)z[i] / temperature;
            top = std::max(top, out[i]);
        }
        double sum = 0.0;
        for (int i = 0; i < count; i++) sum += std::exp(out[i] - top);
        double const all = top + std::log(sum);
        for (int i = 0; i < count; i++) out[i] -= all;
    }

    // One choice, sampled with u in [0, 1).
    inline int pick(double const* logp, int count, double u) {
        double sum = 0.0;
        for (int i = 0; i < count; i++) {
            sum += std::exp(logp[i]);
            if (u < sum) return i;
        }
        return count - 1;
    }

    // The best guess: no change unless one is likelier than none; then the likeliest tick.
    inline int best(double const* logp, int count) {
        if (logp[0] >= std::log(0.5)) return 0;
        int at = 1;
        for (int i = 2; i < count; i++)
            if (logp[i] > logp[at]) at = i;
        return at;
    }

    inline double entropy(double const* logp, int count) {
        double h = 0.0;
        for (int i = 0; i < count; i++) h -= std::exp(logp[i]) * logp[i];
        return h;
    }

    // The K ticks ahead: the button on each, and how sure the network was of it.
    struct Plan {
        int n = 0;            // ticks planned (0: none)
        int at = 0;           // the next one
        bool before = false;  // the button this plan expects going into it
        bool held[kMaxTicks] = {};
        float logit[kMaxTicks] = {};  // of "held", given no change earlier in the plan

        // A new look is due: all played, or something else changed the button.
        bool due(bool prev) const { return at >= n || prev != before; }

        void make(bool prev, int choice, double const* logp, int ticks) {
            n = ticks;
            at = 0;
            before = prev;
            // rest: the share of every choice still open from tick i on
            double rest = 1.0;
            for (int i = 0; i < ticks; i++) {
                bool const changed = choice > 0 && i >= choice - 1;
                held[i] = changed ? !prev : prev;
                double const flip = std::exp(logp[i + 1]);
                if (choice > 0 && i > choice - 1) {
                    logit[i] = (float)(held[i] ? kSure : -kSure);
                } else {
                    double const share = rest > 0.0 ? std::clamp(flip / rest, 0.0, 1.0) : 1.0;
                    double const z =
                        std::clamp(std::log(std::max(share, 1e-12)) - std::log(std::max(1.0 - share, 1e-12)), -kSure, kSure);
                    logit[i] = (float)(prev ? -z : z);
                }
                rest -= flip;
            }
        }

        // The next tick's button (due() is false).
        bool next() {
            before = held[at];
            return held[at++];
        }
        float logitNow() const { return at < n ? logit[at] : 0.0f; }
    };

} // namespace gucci::ai::window
