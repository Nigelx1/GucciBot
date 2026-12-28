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

    // Ctrl or Alt itself, picked with Shift held: its own press is no other
    // modifier, with the other one held as well it's some other shortcut.
    {
        cases++;
        for (int const key : {0x11, 0xA2, 0xA3, 0x12, 0xA4, 0xA5}) {
            bool const ctrl = key == 0x11 || key == 0xA2 || key == 0xA3;
            int const keys[] = {*captured(key, true), kPrev};
            CHECK(keys[0] == (kShift | key));
            CHECK(find(keys, key, true, otherMods(key, ctrl, !ctrl, false)) == 0);
            CHECK(find(keys, key, false, otherMods(key, ctrl, !ctrl, false)) == -1);  // without Shift
            CHECK(find(keys, key, true, otherMods(key, true, true, false)) == -1);    // Ctrl+Alt+Shift
            CHECK(find(keys, key, true, otherMods(key, ctrl, !ctrl, true)) == -1);    // the Command key too
        }
        // Any other key: each of the three counts, as before.
        CHECK(!otherMods(kRight, false, false, false));
        CHECK(otherMods(kRight, true, false, false) && otherMods(kRight, false, true, false) &&
              otherMods(kRight, false, false, true));
        CHECK(otherMods(kLeftShift, true, false, false) && otherMods(kN, false, true, false));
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

    // Several keys held together.
    {
        cases++;
        constexpr int kH = 'H', kB = 'B', kI = 'I', kT = 'T', kCtrl = 0xA2, kF = 'F';
        int const two[] = {kH, kB}, three[] = {kH, kI, kT}, mods[] = {kCtrl, kF}, one[] = {kLeftShift};
        int const hb = together(two), hit = together(three), cf = together(mods);
        CHECK(isTogether(hb) && keyAt(hb, 0) == kH && keyAt(hb, 1) == kB && keyAt(hb, 2) == 0);
        CHECK(isTogether(hit) && keyAt(hit, 2) == kT && !hasShift(kH));
        CHECK(together(one) == kLeftShift && !isTogether(kLeftShift) && together({}) == 0);
        CHECK(!isTogether(kNext) && !isTogether(0x1203) && !isTogether(0) && !isTogether(-1));
        CHECK(keyAt(cf, 0) == 0x11);  // either Ctrl

        Held held;
        held.on(kH, true);
        CHECK(!completes(hb, kH, held));  // B isn't down
        held.on(kB, true);
        CHECK(completes(hb, kB, held) && completes(hb, kH, held));  // whichever is last
        CHECK(!completes(hit, kB, held) && !completes(kH, kH, held) && !completes(0, kH, held));
        held.on(kI, true);
        held.on(kT, true);
        CHECK(completes(hit, kT, held));  // B held as well doesn't matter
        CHECK(!completes(hb, kT, held));  // T isn't one of them
        held.on(kH, false);
        CHECK(!completes(hit, kT, held) && !completes(hb, kB, held));
        held.clear();
        held.on(0xA3, true);  // the right one
        CHECK(completes(cf, kF, held));
        CHECK(completes(cf, 0xA3, held) == false);  // F isn't down
        held.on(0xA3, false);
        CHECK(!held.has(0x11));
    }

    // Its button: the keys held down together, once the first comes up.
    {
        cases++;
        Pick p;
        CHECK(!p.on('H', true) && p.soFar() == 'H');
        CHECK(!p.on('H', true));  // the same key again
        CHECK(!p.on('X', false));  // was down before the click
        CHECK(p.on('H', false) == 'H' && p.soFar() == 0);
        CHECK(!p.on(kLeftShift, true) && !p.on('B', true) && !p.on('T', true) && !p.on('Q', true));  // three at most
        int const got = *p.on('B', false);
        CHECK(isTogether(got) && keyAt(got, 0) == 0x10 && keyAt(got, 1) == 'B' && keyAt(got, 2) == 'T');
        CHECK(!p.on('T', false));  // the rest coming up is nobody's
        CHECK(p.on(0x1203, true) == 0x1203);  // a controller's, at once
    }

    if (fails) {
        std::printf("tab hotkey tests: %d failure(s) in %d case(s)\n", fails, cases);
        return 1;
    }
    std::printf("tab hotkey tests: all %d case(s) passed\n", cases);
    return 0;
}
