// The pause's let-go rules (src/hooks/pause_hold.hpp), outside the game: which
// buttons a macro leaves down, and which key-ups come too late to let go of
// anything. Run by run_tests.bat.
#include "hooks/pause_hold.hpp"

#include <cstdio>

using namespace gucci;
using namespace gucci::pausehold;

static int fails = 0;
#define CHECK(c)                                             \
    do {                                                     \
        if (!(c)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #c); \
            fails++;                                         \
        }                                                    \
    } while (0)

static constexpr int Jump = 1, Left = 2, Right = 3;

static gb::Action in(uint32_t frame, int button, bool down, bool player2 = false) {
    return {frame, static_cast<gb::ActionType>(button), down, player2};
}

static int count(Buttons held) {
    int n = 0;
    for (auto& side : held.down)
        for (bool d : side)
            n += d;
    return n;
}

int main() {
    int cases = 0;

    // a press is down until its release, each button on its own
    {
        cases++;
        std::vector<gb::Action> const m{in(10, Jump, true), in(20, Right, true), in(30, Jump, false)};
        CHECK(count(heldByMacro(m, 0, false, false)) == 0);
        CHECK(heldByMacro(m, 1, false, false).at(false, Jump));
        auto held = heldByMacro(m, m.size(), false, false);
        CHECK(count(held) == 1 && held.at(false, Right) && !held.at(false, Jump) && !held.at(false, Left));
        CHECK(count(heldByMacro(m, 99, false, false)) == 1);  // a count past the end is the whole macro
    }
    // a 1-player level has one side: either side's event is player 1's, and
    // Flip 2-Player Controls (which stores every press as player 2's) changes nothing
    {
        cases++;
        std::vector<gb::Action> const m{in(10, Jump, true, true)};
        for (bool flipped : {false, true}) {
            auto held = heldByMacro(m, 1, false, flipped);
            CHECK(count(held) == 1 && held.at(false, Jump) && held.at(true, Jump));
        }
        std::vector<gb::Action> const both{in(10, Jump, true, false), in(20, Jump, false, true)};
        CHECK(count(heldByMacro(both, 2, false, false)) == 0);
    }
    // a 2-player level keeps them apart, by the side playback queues them on
    {
        cases++;
        std::vector<gb::Action> const m{in(10, Jump, true, false), in(12, Jump, true, true), in(20, Jump, false, false)};
        auto held = heldByMacro(m, m.size(), true, false);
        CHECK(count(held) == 1 && held.at(true, Jump) && !held.at(false, Jump));
        held = heldByMacro(m, m.size(), true, true);
        CHECK(count(held) == 1 && held.at(false, Jump) && !held.at(true, Jump));
    }
    // a death or a restart lets go of everything; a TPS change of nothing
    {
        cases++;
        for (auto end : {gb::ActionType::Death, gb::ActionType::Restart, gb::ActionType::RestartFull}) {
            std::vector<gb::Action> m{in(10, Jump, true), in(11, Right, true), {20, end, false, false}};
            CHECK(count(heldByMacro(m, 3, true, false)) == 0);
            m.push_back(in(30, Left, true));
            CHECK(count(heldByMacro(m, 4, true, false)) == 1);
        }
        std::vector<gb::Action> const m{in(10, Jump, true), {20, gb::ActionType::TPS, false, false, 480.0}};
        CHECK(count(heldByMacro(m, 2, false, false)) == 1);
    }
    // a click still to come: Mirror Inputs answers it on the other side, in
    // 2-player levels only
    {
        cases++;
        Buttons held{true};
        held.click(false, Jump, true, Mirror::Off);
        CHECK(count(held) == 1 && held.at(false, Jump));
        held.click(true, Right, true, Mirror::On);
        CHECK(count(held) == 3 && held.at(true, Right) && held.at(false, Right));
        held.click(false, Right, false, Mirror::On);
        CHECK(count(held) == 1);
        held.click(false, Jump, false, Mirror::Inverted);
        CHECK(count(held) == 1 && held.at(true, Jump) && !held.at(false, Jump));
        held.click(true, Jump, false, Mirror::Inverted);
        CHECK(count(held) == 1 && held.at(false, Jump) && !held.at(true, Jump));
        Buttons one{false};
        one.click(true, Jump, true, Mirror::Inverted);
        CHECK(count(one) == 1 && one.at(false, Jump));
    }
    // no pause yet: no key-up is late
    {
        cases++;
        LateKeyUps late;
        CHECK(!late.take(false, Jump, false) && !late.take(true, Right, false) && !late.take(false, Jump, true));
    }
    // after a pause every key-up is, until that side's button is pressed again
    {
        cases++;
        LateKeyUps late;
        late.afterPause();
        CHECK(late.take(false, Jump, false) && late.take(false, Jump, false));  // the held key, then Resume's Space
        CHECK(late.take(true, Jump, false) && late.take(false, Left, false) && late.take(true, Right, false));
        CHECK(!late.take(false, Jump, true));   // the next click
        CHECK(!late.take(false, Jump, false));  // and its own let-go
        CHECK(late.take(true, Jump, false));    // the other side's is still late
        late.afterPause();
        CHECK(late.take(false, Jump, false));
    }
    // a whole tick's clicks at once: the same answer and the same marks as
    // taking them one by one, and the marks left alone when one is late. Every
    // set of marks, every tick of up to three clicks, every number to skip.
    {
        cases++;
        struct Click {
            bool m_isPlayer2;
            int m_button;
            bool m_isPush;
        };
        auto const same = [](LateKeyUps const& a, LateKeyUps const& b) {
            for (int side = 0; side < 2; ++side)
                for (int button = Jump; button <= Right; ++button)
                    if (a.due[side][button] != b.due[side][button])
                        return false;
            return true;
        };
        int wrong = 0, late = 0, ticks = 0;
        for (int marks = 0; marks < 64; ++marks) {
            LateKeyUps before;
            for (int i = 0; i < 6; ++i)
                before.due[i / 3][1 + i % 3] = marks >> i & 1;
            for (int n = 0, all = 1; n <= 3; ++n, all *= 12) {
                for (int code = 0; code < all; ++code) {
                    std::vector<Click> clicks;
                    for (int i = 0, c = code; i < n; ++i, c /= 12)
                        clicks.push_back({c % 12 >= 6, 1 + c % 3, c % 6 >= 3});
                    for (int skip = 0; skip <= n; ++skip) {
                        LateKeyUps one = before, whole = before;
                        bool any = false;
                        for (int i = skip; i < n; ++i)
                            any |= one.take(clicks[i].m_isPlayer2, clicks[i].m_button, clicks[i].m_isPush);
                        bool const found = whole.anyIn(clicks, skip);
                        wrong += found != any || !same(whole, any ? before : one);
                        late += any;
                        ++ticks;
                    }
                }
            }
        }
        CHECK(wrong == 0);
        CHECK(late > 0 && late < ticks);
    }
    // the flag around GD's own pause comes off with the scope
    {
        cases++;
        CHECK(!g_inGdPause);
        {
            InGdPause inPause;
            CHECK(g_inGdPause);
        }
        CHECK(!g_inGdPause);
    }

    std::printf("pause hold: %d cases, %d failed\n", cases, fails);
    return fails ? 1 : 0;
}
