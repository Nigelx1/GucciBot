#pragma once

// GucciBot (2026-12-22): the menu window's size and place as Text size goes
// past 1.40x and comes back (Settings > Look; ui/shell.cpp's drawMain). Past
// it the window grows with the text (Look::roomScale). Scaling whatever it was
// at the last change lost some each time: held inside a small screen on the
// way up, it came back smaller than it started, and not where it was.
//
// So the size and place it has at 1.40x and under are kept, its home. Every
// bigger size is worked out from them, and at 1.40x and under it's home again,
// to the pixel. What the player drags or resizes while it's big changes its
// home too. At 1.40x and under nothing here touches the window.
//
// Nothing of ImGui's or the game's in here: tools/run_menufit_tests.cpp runs
// it offline.

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace gucci::ui::menufit {

    // The gap the menu keeps from the game window's edges.
    inline constexpr float kMargin = 8.f;

    // The menu's size the first time it opens in a launch, and the least it
    // can be made, at 1.40x Text size and under.
    inline constexpr float kFirstW = 720.f;
    inline constexpr float kFirstH = 500.f;
    inline constexpr float kLeastW = 520.f;
    inline constexpr float kLeastH = 360.f;

    // A window along one side of the screen: where it starts, how long it is.
    struct Span {
        float at = 0.f;
        float size = 0.f;
    };

    struct Place {
        Span x;
        Span y;
    };

    namespace detail {

        // What the screen has for the menu.
        inline float room(float screen) {
            return std::max(1.f, screen - 2.f * kMargin);
        }

        inline float inside(float at, float size, float screen) {
            return std::round(std::clamp(at, kMargin, std::max(kMargin, screen - kMargin - size)));
        }

        // By more than ImGui's rounding to whole pixels.
        inline bool changed(float a, float b) {
            return std::fabs(a - b) > 1.f;
        }

        struct Axis {
            float first;
            float least;
            Span home{};  // at 1.40x and under
            Span put{};   // where it was last put (or first opened)

            // Its home grown `grow` times about its middle, inside the screen.
            Span grown(float grow, float screen) const {
                float const most = room(screen);
                float const size = std::floor(std::clamp(home.size * grow, std::min(least * grow, most), most));
                return {inside(home.at + (home.size - size) * 0.5f, size, screen), size};
            }

            // A first open: in the middle of the screen (drawMain puts it there).
            void open(float grow, float screen) {
                home.size = std::floor(std::min(first, room(screen)));
                home.at = std::round((screen - home.size) * 0.5f);
                put = grown(grow, screen);
            }

            // Its home, from where the window is now: that, at 1.40x and
            // under. Past it, only what the player changed since it was put
            // there (the screen may have held it back).
            void takeIn(Span const& now, float grow) {
                if (grow <= 1.f) {
                    home = now;
                    return;
                }
                bool const resized = changed(now.size, put.size);
                if (!resized && !changed(now.at, put.at))
                    return;
                float const middle = now.at + now.size * 0.5f;
                if (resized)
                    home.size = std::round(now.size / grow);
                home.at = std::round(middle - home.size * 0.5f);
            }

            // The game's window changed size while the menu was big: what
            // drawMain does with the menu itself at 1.40x and under.
            void fitHome(float screen) {
                home.size = std::min(home.size, std::floor(room(screen)));
                home.at = inside(home.at, home.size, screen);
            }
        };

    } // namespace detail

    class Fit {
    public:
        // Every frame, before the window's Begin: where it has to go now, or
        // nothing when it stays where it is. `now`: the window as it is, or
        // nothing when it hasn't been drawn yet (a launch's first open, and
        // after the game's window was made again, full screen on or off).
        std::optional<Place> step(std::optional<Place> const& now, float screenW, float screenH, float grow) {
            bool const newScreen = screenW != m_screenW || screenH != m_screenH;
            float const was = std::exchange(m_grow, grow);
            m_screenW = screenW;
            m_screenH = screenH;
            if (!now) {
                m_x.open(grow, screenW);
                m_y.open(grow, screenH);
                return std::nullopt;
            }
            if (grow == was && (grow <= 1.f || !newScreen))
                return std::nullopt;
            m_x.takeIn(now->x, was);
            m_y.takeIn(now->y, was);
            if (newScreen) {
                m_x.fitHome(screenW);
                m_y.fitHome(screenH);
            }
            m_x.put = grow <= 1.f ? m_x.home : m_x.grown(grow, screenW);
            m_y.put = grow <= 1.f ? m_y.home : m_y.grown(grow, screenH);
            return Place{m_x.put, m_y.put};
        }

    private:
        detail::Axis m_x{kFirstW, kLeastW};
        detail::Axis m_y{kFirstH, kLeastH};
        float m_grow = 1.f;
        float m_screenW = 0.f;
        float m_screenH = 0.f;
    };

} // namespace gucci::ui::menufit
