#pragma once

// The interface's visual system: a palette worked out from the active theme
// every frame, the fonts, and the ImGui style they are applied through.
// Pages never pick raw colours; they ask for a Tone or a palette slot.

#include <imgui.h>

namespace gucci::ui {

    enum class Tone { Plain, Accent, Good, Warn, Bad, Muted };
    enum class Font { Body, Small, Strong, Title, Display };

    struct Palette {
        ImVec4 accent;     // the theme's colour (animated when the theme or a setting asks)
        ImVec4 onAccent;   // text drawn on top of the accent
        ImVec4 backdrop;   // window background
        ImVec4 surface;    // cards
        ImVec4 raised;     // controls sitting on a card
        ImVec4 ink;        // main text
        ImVec4 muted;      // secondary text
        ImVec4 line;       // borders and dividers
        ImVec4 good, warn, bad;
        // A mark answered among marks in the accent (the Trainer's click
        // bar: a macro press you answered). Good, unless good is too close
        // to the accent to tell apart; then gold, or white (setHit).
        // `hitName` names it for the words that do.
        ImVec4 hit;
        const char* hitName = "green";
        float radius = 6.f;
        float opacity = 0.96f;
        // A look where a see-through accent or tone would go grey (the JMF
        // look: yellow over indigo, complementary colours): chips, notes and
        // a disabled button are filled with `tint`, a solid colour, the
        // selected page in the sidebar is lit in the accent, and the click
        // bar's blocks are solid. refresh() sets it off; the JMF look on.
        bool solidTints = false;
        ImVec4 tint{};
        // A scene's own edge round the cards (SolarBot's: the level's orange
        // outline with a dimmed gold line just inside it), in place of `line`.
        // Off unless `on`: refresh() turns it off, the scene's look on
        // (kit::BeginCard and EndCard).
        struct CardEdge {
            bool on = false;
            ImVec4 outer{}, inner{};
        } cardEdge;
        // ... and its frame for the page you're on in the sidebar (SolarBot's):
        // an outer line, an inner one, the card's fill, the page's name in
        // `ink` and a gem at the frame's end. Off unless `on`, as above
        // (ui/shell.cpp drawMain).
        struct PageFrame {
            bool on = false;
            ImVec4 outer{}, inner{}, ink{}, gem{};
        } pageFrame;
        // The theme is light (RondoBot's white): a hover or press darkens
        // instead of lifting (shade()), and good/warn/bad are deeper ones that
        // read on white. Set with setLight().
        bool light = false;
    };

    class Look {
    public:
        Palette pal;

        // Load the fonts into ImGui's atlas. Once, from the ImGui setup call,
        // baked for `savedScale`, the saved Text size (rasterFor). It also
        // hooks the start of every ImGui frame to beforeFrame().
        void loadFonts(float savedScale);
        // Between frames (ImGui's NewFramePre hook, before it locks the
        // atlas), once no control is held (the Text size slider let go): the
        // sizes that follow Text size settle on it (settledTextScale), and
        // the fonts are baked again when it has crossed 1.40x, so 2.00x is
        // drawn from glyphs that big, not from 1.00x ones stretched.
        void beforeFrame();
        // Recompute the palette from the active theme and push it into
        // ImGui's style. Once per frame, before anything is drawn.
        void refresh();

        ImFont* font(Font f) const;
        ImVec4 tone(Tone t) const;
        // Big bold glyphs for a word drawn large over the game (the Trainer
        // lane's PERFECT / EARLY 1f / LATE 2f / MISS): the baked size nearest
        // `px` from above, so it's drawn crisp rather than stretched from a
        // 15-pixel font. Only capitals, digits, space, + - and f are baked.
        // Null when no font file loaded (then use font(Font::Strong)).
        ImFont* bigFont(float px) const;

        // Screen pixels per ImGui unit. 1 on Windows and macOS. On a phone or
        // tablet the whole interface (fonts, spacing, every size a page uses)
        // is drawn this many times bigger, worked out from the screen's size
        // and times menuScale; refresh() hands it to imgui-cocos.
        float deviceScale() const;

        // Look options (saved settings, see Settings page).
        float textScale = 1.f;
        // Settings > Look > Text size goes 0.80x to 2.00x (since 2.1; it
        // stopped at 1.40x before). The menu's fixed sizes (the sidebar and
        // its rows, the windows' widths, the popups, the Frame Editor's lanes)
        // were made for text up to 1.40x: past it they grow with the text by
        // roomScale(), so whatever fit at 1.40x still fits. It is exactly 1 at
        // 1.40x and under, where nothing changes, and 2.00 / 1.40 at 2.00x.
        static constexpr float kMaxTextScale = 2.f;
        static constexpr float kRoomyTextScale = 1.4f;
        float roomScale() const;
        // textScale as it was the last time no control was held (beforeFrame).
        // The sizes that follow Text size (roomScale, the Windows layout's
        // cards) use it, so they move once the slider is let go: moved under
        // the held slider, they moved the slider itself, and so its value,
        // with the mouse held still.
        float settledTextScale() const { return m_settledText; }
        bool accentCycle = false;   // slowly cycle the accent's hue
        float accentCycleRate = 0.5f;
        bool effects = true;        // small animations, a theme's pulsing accent (Red Kingdom's, SolarBot's)
                                    // and the moving backdrops (BrrrBot's snow, the JMF sky, SolarBot's Janet)
        float menuScale = 1.f;      // Android and iOS: bigger or smaller than deviceScale picks
        // Settings > Look > Menu opacity: how solid the menu's windows and
        // cards are, times the theme's own (1 = the theme as it is). The full
        // menu and Compact mode only, never the boxes over the level
        // (ui/shell.cpp MenuSeeThrough). Text and controls stay solid.
        float menuOpacity = 1.f;
        static constexpr float kMinMenuOpacity = 0.4f;  // under this a bright level shows through the text
        // What MenuSeeThrough has the fills at right now (1 outside it), for
        // a look that sets its own card colour inside it (the JMF page's).
        float menuSeeThrough = 1.f;

    private:
        // How many times their size the fonts are baked for a Text size:
        // m_baseRaster up to 1.40x, bigger past it (look.cpp).
        float rasterFor(float scale) const;
        // Adds every font to ImGui's atlas, baked `raster` times its size.
        void addFonts(float raster);
        // The atlas made again at `raster` and put in the texture imgui-cocos
        // made for it; back to what it was if the GPU can't take that size.
        bool rebuildFonts(float raster);

        ImFont* m_fonts[5] = {};
        static constexpr int kBigSizes = 4;
        ImFont* m_big[kBigSizes] = {};
        float m_bigPx[kBigSizes] = {};
        float m_fontRaster = 1.f;   // the fonts were loaded this many times their size (addFonts)
        float m_baseRaster = 1.f;   // ... up to 1.40x Text size: 1, or a phone's screen (loadFonts)
        float m_rasterRefused = 0.f;  // a raster the GPU couldn't take this launch (rebuildFonts)
        float m_settledText = 1.f;    // settledTextScale(), set by beforeFrame
    };

    Look& look();

    ImU32 u32(const ImVec4& c, float alphaScale = 1.f);
    ImVec4 withAlpha(const ImVec4& c, float a);
    ImVec4 mix(const ImVec4& a, const ImVec4& b, float t);
    // Relative luminance, for picking readable text on a colour.
    float luminance(const ImVec4& c);
    // How well one colour reads on another, as the WCAG ratio: 1 (the same)
    // to 21 (black on white). Text wants 4.5, a short tag 3.
    float contrast(const ImVec4& a, const ImVec4& b);

    // Lights a palette for a dark or a light background: Palette::light and
    // the good/warn/bad that read on it. refresh() picks from the theme; the
    // JMF page's look, always dark, sets dark back.
    void setLight(Palette& p, bool light);
    // Works out Palette::hit and hitName from the palette's good, accent,
    // surface and raised: the first of good, gold and white that stands
    // apart from the accent and from the click bar's background (a raised
    // tint over a card) by 1.25:1 or more, the WCAG ratio, or, when none
    // does, the one that stands apart the most. By contrast, never by theme
    // name, so a custom theme goes through it too. With `accents`, the
    // accent is judged at each of them (refresh() passes its breath, so the
    // choice holds still while it pulses). refresh() calls it; a look that
    // changes the accent or the cards afterwards (the JMF look) calls it again.
    void setHit(Palette& p, const ImVec4* accents = nullptr, int count = 0);
    // A colour moved by `amount` the way a hover or a press moves it: lighter
    // on a dark palette, darker on a light one (look().pal.light).
    ImVec4 shade(const ImVec4& c, float amount);
    // The colour the cards are outlined in (kit::BeginCard): the palette's
    // line, or a scene's own edge when it has one (SolarBot's orange).
    // GucciBot's mark at the top of the sidebar is drawn in it too.
    ImVec4 outline(const Palette& p);
    // How opaque a box over the level is (Calculate's, the pathfinders',
    // Video Mode's bar): `dark` on a dark theme, near opaque on a light one,
    // whose dark text would sit on a grey veil over a dark level.
    float overLevelAlpha(float dark);

    // Pushes a font for the lifetime of the scope (no-op when it failed to load).
    class UseFont {
    public:
        explicit UseFont(Font f);
        ~UseFont();
        UseFont(const UseFont&) = delete;
        UseFont& operator=(const UseFont&) = delete;

    private:
        bool m_pushed = false;
    };

} // namespace gucci::ui
