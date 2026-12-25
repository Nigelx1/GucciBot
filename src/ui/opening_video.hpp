#pragma once

// The opening video (Nigel, 2026-12-25): "the first thing you see when you open
// the game is a video, then afterwards everything works as normal". His video,
// resources/opening.mp4 with its sound in resources/opening.ogg, plays over the
// main menu the first time it shows in a launch, full screen, and fades into
// the menu. Only Esc skips it, and nothing on the screen says so.
//
// The switch, in his words: "when you open the menu for the first time, the
// switch should be like the first thing you see, and what you do with it is
// the default, leave it on and the video plays every time, turn it off and it
// stops, each time you open it afterwards, the switch is in settings".
//
// The menu's music is held while it plays and starts when it's over; so do the
// main menu's popups (the setup check, a newer GucciBot). It never plays while
// GucciBot is switched off, stands down for another bot or wears GBot's
// disguise. If the game goes down while it plays, it doesn't play by itself
// again until it's switched back on.
//
// Windows and Mac: it's decoded with FFmpeg, as Video Mode does, which
// GucciBot doesn't ship for phones (GB_FFMPEG, core/platform.hpp).

#include "core/platform.hpp"

#include <functional>
#include <matjson.hpp>

namespace cocos2d {
    class CCNode;
}

namespace gucci::openingvideo {

    constexpr bool available() {
        return GB_FFMPEG != 0;
    }

    // From MenuLayer::init: plays it over `menu` on the first main menu of the
    // launch, when it should. Safe to call from more than one hook.
    void menuShown(cocos2d::CCNode* menu);
    // Runs `then` once the video is over; at once when it isn't playing.
    void whenOver(std::function<void()> then);
    bool playing();

    // Settings > Opening video.
    bool on();
    void setOn(bool on);
    void watchAgain();
    // Why it can't be watched here (in a level), or nullptr.
    const char* whyNot();

    // The first time the menu opens after it has played, the switch is all the
    // menu shows (ui/shell.cpp): true from then until Done or the menu closing.
    bool asking();
    void answered();

    // For gucci_opening_video (test launches): what it's doing and what came of it.
    matjson::Value state();
    void skip(const char* why);
    // A test launch plays nothing unless GUCCIBOT_OPENING_VIDEO=1 asks for it.
    // forget: as if this were the first launch with it.
    void forget();

} // namespace gucci::openingvideo
