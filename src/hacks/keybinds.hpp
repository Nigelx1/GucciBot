#pragma once

#include <cstdint>

// GucciBot's keyboard hook (hacks/keybinds.cpp), as far as Assistant Access
// needs it (mcp/keys_tool.cpp): whether a key went on to the game.

namespace gucci::keybinds {

    // Key-downs (not repeats) of that key code the hook handed on to the game
    // since launch, and the ones it kept (the Frame Editor's Ctrl keys, a
    // key-capture control's key, Compact Mode's tab hotkeys). 0 on iOS (no
    // hook there).
    uint32_t handedOn(int keyCode);
    uint32_t kept(int keyCode);

    // Ctrl is down on the game's keyboard (ui::ctrlHeld reads it). Geode 6 on
    // Windows: what GucciBot's own KeyboardInputEvent listener saw; elsewhere
    // the keyboard dispatcher's modifier. false on iOS.
    bool ctrlDown();
    // ... and Shift (ui::shiftHeld reads it), the same way.
    bool shiftDown();

} // namespace gucci::keybinds
