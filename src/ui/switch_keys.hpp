#pragma once

// A hotkey for any switch in the menu: right-click the switch, then press a
// key, or two or three together (2026-12-27).
//
// A switch is known by where it is: its page, its card (and the switches it's
// under there), its row. When its
// hotkey goes down, its page is drawn once into a hidden window off screen, as
// the search box draws them all (ui/search.hpp), and the switch there takes a
// click. So the page's own code saves it, counts it as a cheat, refuses it
// under Legit only and so on, just as for the mouse.
//
// The ones in the Keybinds card's own list (Noclip, Hitboxes...) keep that
// hotkey: a right-click on their switch sets the same one.
//
// Everything here runs on the main thread.

#include "hacks/key_chord.hpp"

#include <functional>
#include <list>
#include <string>
#include <string_view>

namespace gucci::ui::switchkeys {

    struct Bound {
        std::string page, card, row;
        int nth = 0;  // the same row again in that place: 1 for the second one
        int key = 0;
    };

    // ---- where the kit is drawing (ui/kit.cpp, ui/search.cpp)

    void page(const char* title);  // nullptr: no page (Compact Mode), its switches can't have one
    void tab(const char* label);   // a tab on that page; nullptr: none
    void card(const char* title);
    void row(const char* label);   // nullptr: the row has ended
    // What a switch opens under itself (kit::FeatureBegin), till the end of it.
    // GucciBot (2026-12-27): "Black orb UFO loop" is there for both players,
    // and player 1's isn't drawn while they're off. Counted, player 2's was the
    // first one on the page and the second one in the hidden drawing.
    void feature(const char* label);
    void featureEnd();

    // In kit::Switch. Right after its button: whether its hotkey presses it
    // now (`on`: what it becomes). At its end: its right-click window.
    bool pressedByKey(bool on);
    void rightClick();

    // ---- the keyboard (hacks/keybinds.cpp)

    // A key went down: every switch whose hotkey that is takes a press in the
    // next frame.
    void press(std::function<bool(int hotkey)> const& isHotkey);
    bool anyCompletes(int key, keychord::Held const& held);

    // ---- the shell (ui/shell.cpp)

    // The page to draw hidden this frame, if any, then done().
    std::string const* wantedPage();
    void done();
    std::list<Bound>& all();
    void load();
    void save();
    // The fixed hotkey of this switch, if it's one of those.
    int* fixedKey(std::string_view card, std::string_view row);

} // namespace gucci::ui::switchkeys
