#pragma once

#include <Geode/platform/cplatform.h>

// "Playing GucciBot" on the player's own Discord profile (Nigel, 2026-12-28).
// Off until they turn it on in Settings.
//
// Discord's desktop app listens on this computer for programs that want to say
// what they're doing: a named pipe on Windows, a socket on a Mac. That's the
// whole connection: no login, no token, nothing sent over the network from
// here. Phones have nothing like it. The application's number is public.
//
// Taken off the profile again when it's switched off, while GucciBot itself is
// off or disguised, and by Discord when the game closes.

namespace gucci::discord {

    constexpr bool available() {
#ifdef GEODE_IS_DESKTOP
        return true;
#else
        return false;
#endif
    }

    // Both saved.
    bool on();
    void setOn(bool on, bool save = true);
    bool showsLevel();
    void setShowsLevel(bool on, bool save = true);

    // Discord's app is there and has it.
    bool connected();

    // Once a drawn frame (ui/shell.cpp): once a second it looks at what's
    // going on. The talking happens on a thread of its own.
    void service();

} // namespace gucci::discord
