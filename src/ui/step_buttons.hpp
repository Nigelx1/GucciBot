#pragma once

// The frame stepper's buttons over the level: one tick back, pause, one tick
// forward (2026-12-28). For phones, which have no keys for it: the menu's own
// buttons take one finger at a time (ImGui has a single pointer), so the click
// couldn't be held while stepping. These are cocos', and every finger is its
// own. Off by default; where they sit is saved.

namespace gucci::ui::stepbuttons {

    // Phones, and a test launch anywhere.
    bool possible();
    bool on();
    void setOn(bool on, bool save = true);

    // They follow a finger until one is tapped without moving it.
    bool moving();
    void startMoving();

    // Once a drawn frame (ui/shell.cpp).
    void service();

} // namespace gucci::ui::stepbuttons
