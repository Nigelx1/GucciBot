// Compact Mode's tab hotkeys (src/hacks/key_chord.hpp), outside the game: a
// hotkey that holds Shift, how its button takes one, which key is one, and
// that a press kept from the game is kept whole. Run by run_tests.bat.
#include "hacks/key_chord.hpp"

#include <cstdio>

using namespace gucci::keychord;

static int fails = 0;
#define CHECK(c)                                             \
    do {                                                     \
        if (!(c)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #c); \
            fails++;                                         \
        }                                                    \
    } while (0)

namespace {
    constexpr int kLeft = 0x25, kRight = 0x27, kLeftShift = 0xA0, kRightShift = 0xA1, kEscape = 0x1B, kN = 'N';
    constexpr int kNext = kShift | kRight, kPrev = kShift | kLeft;
} // namespace

int main() {
    int cases = 0;

    // The saved number: a key with Shift on top, and the plain ones as they were.
    cases++;
    CHECK(hasShift(kNext) && keyOf(kNext) == kRight);
    CHECK(!hasShift(kRight) && keyOf(kRight) == kRight);
    CHECK(!hasShift(0) && keyOf(0) == 0);
    CHECK(!hasShift(0x1203) && keyOf(0x1203) == 0x1203);  // a controller's stick, cocos's highest code
    CHECK(!hasShift(-1) && keyOf(-1) == -1);              // a damaged save

    // Its button: Shift alone goes on waiting, then the key takes it along.
    cases++;
    CHECK(!captured(kLeftShift, true) && !captured(kRightShift, true) && !captured(0x10, true));
    CHECK(!captured(kLeftShift, false));
    CHECK(captured(kRight, true) == kNext);
    CHECK(captured(kRight, false) == kRight);
    CHECK(keyOf(*captured(kEscape, true)) == kEscape);  // Escape unbinds with Shift held too
    CHECK(captured(kEscape, false) == kEscape);

    // Which hotkey a press is.
    {
        cases++;
        int const keys[] = {kNext, kPrev};
        CHECK(find(keys, kRight, true, false) == 0);
        CHECK(find(keys, kLeft, true, false) == 1);
        CHECK(find(keys, kRight, false, false) == -1);  // a plain arrow moves the player
        CHECK(find(keys, kRight, true, true) == -1);    // Ctrl+Shift+Right is something else
        CHECK(find(keys, kLeftShift, true, false) == -1);
        CHECK(find(keys, 0, true, false) == -1);

        // Unbound: no key is one.
        int const none[] = {0, 0};
        CHECK(find(none, 0, false, false) == -1);
        CHECK(find(none, kRight, true, false) == -1);

        // One without Shift works whatever is held, as every other hotkey.
        int const plain[] = {kN, kPrev};
        CHECK(find(plain, kN, false, false) == 0);
        CHECK(find(plain, kN, true, false) == 0);
        CHECK(find(plain, kN, false, true) == 0);

        // Right for one and Shift+Right for the other: Shift tells them apart.
        int const both[] = {kRight, kNext};
        CHECK(find(both, kRight, false, false) == 0);
        CHECK(find(both, kRight, true, false) == 1);
    }

    int const keys[] = {kNext, kPrev};

    // A press taken is taken whole: its repeats and its release, even with
    // Shift let go first, and it counts once.
    {
        cases++;
        Taken t;
        auto e = t.on(keys, kRight, true, false, true, false, true);
        CHECK(e.mine && e.pressed == 0);
        for (int i = 0; i < 5; ++i) {
            e = t.on(keys, kRight, true, true, true, false, true);
            CHECK(e.mine && e.pressed == -1);
        }
        e = t.on(keys, kRight, true, true, false, false, true);  // Shift is up, the arrow still held
        CHECK(e.mine && e.pressed == -1);
        e = t.on(keys, kRight, false, false, false, false, true);
        CHECK(e.mine && e.pressed == -1);
        // The next plain press is the game's again, all of it.
        CHECK(!t.on(keys, kRight, true, false, false, false, true).mine);
        CHECK(!t.on(keys, kRight, true, true, false, false, true).mine);
        CHECK(!t.on(keys, kRight, false, false, false, false, true).mine);
    }

    // The window closed (or a text box took over) while the arrow was held:
    // its release is still kept.
    {
        cases++;
        Taken t;
        CHECK(t.on(keys, kLeft, true, false, true, false, true).pressed == 1);
        CHECK(t.on(keys, kLeft, false, false, true, false, false).mine);
    }

    // A key the game already had stays the game's, even once Shift goes down.
    {
        cases++;
        Taken t;
        CHECK(!t.on(keys, kRight, true, false, false, false, true).mine);
        CHECK(!t.on(keys, kRight, true, true, true, false, true).mine);
        CHECK(!t.on(keys, kRight, false, false, true, false, true).mine);
        // And while it's held, the other arrow with Shift is still a hotkey.
        CHECK(!t.on(keys, kRight, true, false, false, false, true).mine);
        CHECK(t.on(keys, kLeft, true, false, true, false, true).pressed == 1);
        CHECK(t.on(keys, kLeft, false, false, true, false, true).mine);
        CHECK(!t.on(keys, kRight, false, false, true, false, true).mine);
    }

    // Not listening (the window hidden, or typing): the game's, all of it.
    {
        cases++;
        Taken t;
        CHECK(!t.on(keys, kRight, true, false, true, false, false).mine);
        CHECK(!t.on(keys, kRight, true, true, true, false, false).mine);
        CHECK(!t.on(keys, kRight, false, false, true, false, false).mine);
    }

    // A release that never came: the next press of that key starts clean.
    {
        cases++;
        Taken t;
        CHECK(t.on(keys, kRight, true, false, true, false, true).mine);
        CHECK(!t.on(keys, kRight, true, false, false, false, true).mine);
        CHECK(!t.holds(kRight));
        CHECK(!t.on(keys, kRight, false, false, false, false, true).mine);
        // And taken twice in a row counts twice, with one release each.
        CHECK(t.on(keys, kRight, true, false, true, false, true).pressed == 0);
        CHECK(t.on(keys, kRight, true, false, true, false, true).pressed == 0);
        CHECK(t.on(keys, kRight, false, false, true, false, true).mine);
        CHECK(!t.on(keys, kRight, false, false, true, false, true).mine);
    }

    if (fails) {
        std::printf("tab hotkey tests: %d failure(s) in %d case(s)\n", fails, cases);
        return 1;
    }
    std::printf("tab hotkey tests: all %d case(s) passed\n", cases);
    return 0;
}
