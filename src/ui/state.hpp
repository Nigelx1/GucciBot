#pragma once

// Interface-internal state shared between the shell, the kit and the pages.
// Not for use outside src/ui/ (that is what ui.hpp is for).

namespace gucci::ui::detail {

    // The key-capture control currently waiting for a key (nullptr: none).
    int* captureTarget();
    void setCaptureTarget(int* target);
    // Its button was drawn in this frame. One that wasn't (its page, its card
    // or its right-click window is gone) stops waiting in the next.
    void captureShown();
    void captureFrameBegin();
    // True once, on the frame after the keyboard hook stored a key into
    // `target` (so the control can report the change).
    bool takeCaptured(int* target);
    // The keys held down for it so far, as a hotkey (0: none yet).
    int capturedSoFar();

} // namespace gucci::ui::detail
