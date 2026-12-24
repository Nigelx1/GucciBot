// The menu window's size and place as Text size goes past 1.40x and back
// (src/ui/menu_fit.hpp), outside the game: untouched at 1.40x and under, back
// exactly where it was after any number of changes, inside the screen while
// it's big, and what the player does to it in between kept. Run by
// run_tests.bat.
#include "ui/menu_fit.hpp"

#include <cstdio>
#include <random>

using namespace gucci::ui::menufit;

static int fails = 0;
#define CHECK(c)                                             \
    do {                                                     \
        if (!(c)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #c); \
            fails++;                                         \
        }                                                    \
    } while (0)

namespace {

    float roomOf(float screen) {
        return std::max(1.f, screen - 2.f * kMargin);
    }

    // The menu's window as drawMain and ImGui handle it: the first open's size
    // and place, ImGui's least and most size and its cutting to whole pixels,
    // and drawMain's move back inside when the game's window changed size.
    struct Menu {
        Fit fit;
        bool there = false;
        Place at;
        float fitW = 0.f, fitH = 0.f;
        int puts = 0;  // how often it was put somewhere

        static float held(float size, float least, float grow, float screen) {
            float const most = roomOf(screen);
            return std::trunc(std::clamp(size, std::min(least * grow, most), most));
        }

        void frame(float w, float h, float grow) {
            auto const to = fit.step(there ? std::optional<Place>(at) : std::nullopt, w, h, grow);
            if (to) {
                at = *to;
                ++puts;
            } else if (!there) {
                at.x.size = std::trunc(std::min(kFirstW * grow, roomOf(w)));
                at.y.size = std::trunc(std::min(kFirstH * grow, roomOf(h)));
                at.x.at = w * 0.5f - at.x.size * 0.5f;
                at.y.at = h * 0.5f - at.y.size * 0.5f;
            }
            there = true;
            at.x = {std::trunc(at.x.at), held(at.x.size, kLeastW, grow, w)};
            at.y = {std::trunc(at.y.at), held(at.y.size, kLeastH, grow, h)};
            if (w != fitW || h != fitH) {
                fitW = w;
                fitH = h;
                at.x.at = detail::inside(at.x.at, at.x.size, w);
                at.y.at = detail::inside(at.y.at, at.y.size, h);
            }
        }

        bool inside(float w, float h) const {
            return at.x.at >= std::min(kMargin, w) && at.y.at >= std::min(kMargin, h) &&
                   (at.x.at + at.x.size <= w - kMargin + 0.5f || at.x.size <= 1.f) &&
                   (at.y.at + at.y.size <= h - kMargin + 0.5f || at.y.size <= 1.f);
        }
    };

    bool same(Place const& a, Place const& b) {
        return a.x.at == b.x.at && a.x.size == b.x.size && a.y.at == b.y.at && a.y.size == b.y.size;
    }

    // Look::roomScale at a Text size.
    float growAt(float text) {
        return std::max(1.f, std::min(text, 2.f) / 1.4f);
    }

} // namespace

int main() {
    int cases = 0;

    // 1.40x and under: nothing here ever moves it, whatever the player or the game's window does.
    {
        cases++;
        Menu m;
        for (int i = 0; i < 40; ++i) {
            m.frame(1280.f, 720.f, growAt(0.8f + 0.015f * static_cast<float>(i)));
            if (i == 5)
                m.at.x.at = 900.f;  // dragged half off the screen
            if (i == 9)
                m.at.y.size = 640.f;
        }
        CHECK(m.at.x.at == 900.f && m.at.y.size == 640.f);
        m.frame(800.f, 600.f, 1.f);
        m.frame(1920.f, 1080.f, 1.f);
        CHECK(m.puts == 0);
    }

    // The first open: 720 x 500 in the middle, and as much bigger as the text.
    {
        cases++;
        Menu small;
        small.frame(1920.f, 1080.f, 1.f);
        CHECK(small.at.x.at == 600.f && small.at.x.size == 720.f && small.at.y.at == 290.f && small.at.y.size == 500.f);
        Menu big;
        big.frame(1920.f, 1080.f, growAt(2.f));
        CHECK(big.at.x.size == 1028.f && big.at.y.size == 714.f && big.puts == 0);
        // Opened big, then back at 1.40x and under: as a first open there.
        big.frame(1920.f, 1080.f, 1.f);
        CHECK(same(big.at, small.at));
    }

    // Back and forth 100 times on a screen that holds the big one back: home to the pixel every time.
    {
        cases++;
        Menu m;
        m.frame(1280.f, 720.f, 1.f);
        Place const home = m.at;
        CHECK(home.y.size == 500.f);
        for (int i = 0; i < 100; ++i) {
            m.frame(1280.f, 720.f, growAt(2.f));
            CHECK(m.at.x.size == 1028.f && m.at.y.size == 704.f && m.inside(1280.f, 720.f));
            m.frame(1280.f, 720.f, growAt(2.f));
            m.frame(1280.f, 720.f, 1.f);
            m.frame(1280.f, 720.f, 1.f);
            CHECK(same(m.at, home));
        }
        CHECK(m.puts == 200);
    }

    // Through every size between, up and down: still home, and always inside.
    {
        cases++;
        Menu m;
        m.frame(1280.f, 720.f, 1.f);
        m.at.x = {31.f, 811.f};
        m.at.y = {77.f, 433.f};
        Place const home = m.at;
        for (int round = 0; round < 20; ++round) {
            for (float t = 0.8f; t <= 2.001f; t += 0.01f) {
                m.frame(1280.f, 720.f, growAt(t));
                CHECK(growAt(t) <= 1.f ? same(m.at, home) : m.inside(1280.f, 720.f));
            }
            for (float t = 2.f; t >= 0.8f; t -= 0.03f)
                m.frame(1280.f, 720.f, growAt(t));
            CHECK(same(m.at, home));
        }
    }

    // Left partly off the screen at 1.00x: inside while it's big, back there after.
    {
        cases++;
        Menu m;
        m.frame(1280.f, 720.f, 1.f);
        m.at.x.at = 1000.f;
        m.at.y.at = -40.f;
        Place const home = m.at;
        m.frame(1280.f, 720.f, growAt(1.7f));
        CHECK(m.inside(1280.f, 720.f));
        m.frame(1280.f, 720.f, 1.f);
        CHECK(same(m.at, home));
    }

    // Dragged while big: its middle goes along, its size at 1.40x doesn't change. Only the way it was dragged.
    {
        cases++;
        Menu m;
        m.frame(1920.f, 1080.f, 1.f);
        m.frame(1920.f, 1080.f, growAt(2.f));
        m.at.x.at += 200.f;
        m.frame(1920.f, 1080.f, growAt(2.f));
        m.frame(1920.f, 1080.f, 1.f);
        CHECK(m.at.x.at == 800.f && m.at.x.size == 720.f && m.at.y.at == 290.f && m.at.y.size == 500.f);
        // A drag of nothing (a click on its empty space) is no change.
        m.frame(1920.f, 1080.f, growAt(2.f));
        m.at.x.at += 1.f;
        m.frame(1920.f, 1080.f, 1.f);
        CHECK(m.at.x.at == 800.f);
    }

    // Resized while big: as much smaller at 1.40x, the other side untouched.
    {
        cases++;
        Menu m;
        m.frame(1920.f, 1080.f, 1.f);
        m.frame(1920.f, 1080.f, growAt(2.f));
        m.at.x.size = 1200.f;  // its right edge, pulled out
        m.frame(1920.f, 1080.f, growAt(2.f));
        m.frame(1920.f, 1080.f, 1.f);
        CHECK(m.at.x.size == 840.f && m.at.y.size == 500.f && m.at.y.at == 290.f);
        m.frame(1920.f, 1080.f, growAt(2.f));
        CHECK(m.at.x.size == 1200.f && m.at.y.size == 714.f);
        // As small as it goes: the least at 1.40x too.
        m.at.x.size = kLeastW * growAt(2.f);
        m.at.y.size = kLeastH * growAt(2.f);
        m.frame(1920.f, 1080.f, growAt(2.f));
        m.frame(1920.f, 1080.f, 1.f);
        CHECK(m.at.x.size == kLeastW && m.at.y.size == kLeastH);
    }

    // The game's window gets smaller while it's big, then bigger: held by the screen, then its full size again.
    {
        cases++;
        Menu m;
        m.frame(1920.f, 1080.f, 1.f);
        m.frame(1920.f, 1080.f, growAt(2.f));
        CHECK(m.at.y.size == 714.f);
        m.frame(800.f, 600.f, growAt(2.f));
        CHECK(m.at.x.size == 784.f && m.at.y.size == 584.f && m.inside(800.f, 600.f));
        m.frame(800.f, 600.f, growAt(2.f));
        m.frame(1920.f, 1080.f, growAt(2.f));
        CHECK(m.at.x.size == 1028.f && m.at.y.size == 714.f && m.inside(1920.f, 1080.f));
        m.frame(1920.f, 1080.f, 1.f);
        CHECK(m.at.x.size == 720.f && m.at.y.size == 500.f && m.inside(1920.f, 1080.f));
        // The screen's hold isn't the player's: changed in the same frame as the text too.
        m.frame(800.f, 600.f, growAt(2.f));
        m.frame(1280.f, 720.f, 1.f);
        CHECK(m.at.x.size == 720.f && m.at.y.size == 500.f && m.inside(1280.f, 720.f));
    }

    // The game's window made again (full screen on or off): ImGui forgot the menu, so it opens as in a new launch.
    {
        cases++;
        Menu m;
        m.frame(1280.f, 720.f, 1.f);
        m.frame(1280.f, 720.f, growAt(2.f));
        m.at.x.at = 8.f;
        m.there = false;
        m.frame(1920.f, 1080.f, growAt(2.f));
        CHECK(m.at.x.size == 1028.f && m.at.y.size == 714.f);
        m.frame(1920.f, 1080.f, 1.f);
        CHECK(m.at.x.at == 600.f && m.at.x.size == 720.f && m.at.y.at == 290.f && m.at.y.size == 500.f);
    }

    // Anything at all: inside the screen while big, and home again after.
    {
        cases++;
        std::mt19937 rng(20261222);
        auto const between = [&](float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(rng); };
        for (int i = 0; i < 20000; ++i) {
            float const w = std::round(between(320.f, 3840.f));
            float const h = std::round(between(200.f, 2160.f));
            Menu m;
            m.frame(w, h, 1.f);
            m.at.x.size = Menu::held(between(200.f, w), kLeastW, 1.f, w);
            m.at.y.size = Menu::held(between(200.f, h), kLeastH, 1.f, h);
            m.at.x.at = std::round(between(-300.f, w));
            m.at.y.at = std::round(between(-100.f, h));
            Place const home = m.at;
            for (int k = 0; k < 4; ++k) {
                float const text = between(1.401f, 2.f);
                m.frame(w, h, growAt(text));
                CHECK(m.inside(w, h));
                // As big as the text asks, or as the screen lets it.
                CHECK(m.at.x.size >= std::min(home.x.size * growAt(text), roomOf(w)) - 1.f);
                CHECK(m.at.y.size >= std::min(home.y.size * growAt(text), roomOf(h)) - 1.f);
            }
            m.frame(w, h, 1.f);
            CHECK(same(m.at, home));
            if (fails > 20)
                break;
        }
    }

    if (fails) {
        std::printf("menu fit tests: %d failure(s) in %d case(s)\n", fails, cases);
        return 1;
    }
    std::printf("menu fit tests: all %d case(s) passed\n", cases);
    return 0;
}
