#pragma once

// The size of the player's hitbox, and a height the player is held at
// (GucciBot, 2026-12-28).
// Both can be changed at any time. While recording, a change goes into the
// macro on the tick it starts on (gb::ActionType::Player), and playback makes
// it on that same tick.
//
// GD works out a player's hitbox from its m_width and m_height: 30 by 30, a
// wave's 10, a spider's 27, times its scale (a mini's is smaller). The small
// box in the middle that dies on the side of a block is a share of the same
// two. So the size is set there, and everything that asks for a player's box
// goes by it: blocks, slopes, hazards, orbs, portals, the hitboxes drawn, and
// every copy of the player that GucciBot moves ahead of the real one. What
// holds the player over the level's floor and under its ceiling is another
// number (m_unkAngle1), and stays GD's.
//
// It counts as a cheat (hacks/safemode.cpp) while a player isn't as GD has it.

#include "core/action_types.hpp"

class GJBaseGameLayer;
class PlayerObject;

namespace gucci::playerbox {

    // --- The Hacks page. The size is both players', a height each one's own. ---

    bool sizeOn();
    void setSizeOn(bool on);
    // The numbers next to that switch, times GD's own size. Saved; the
    // switches aren't.
    float width();
    float height();
    void setSize(float width, float height);

    bool holdOn();
    // At the height each player has now; needs a level.
    void setHoldOn(bool on);
    // In the dual part both players are held, each at a height of its own.
    bool bothHeld();
    float heldAt(bool second = false);
    void setHeldAt(float height, bool second = false);

    // A macro is playing: what a player has is up to it, and what's set above
    // waits until it's done.
    bool macroDecides();

    // Recording: what the run began with, which a restart goes back to
    // unless the change came with no run going, or `keepNow` was asked for.
    gb::PlayerBox began();
    bool keepsNow();
    void keepNow();

    // --- Safe mode ---

    // A player isn't as GD has it.
    bool changed();

    // --- The engine ---

    // What player 1 or 2 has on this tick.
    gb::PlayerBox now(bool player2);

    // As a tick starts, before its inputs: what changed goes into the
    // recording, and the players get their size.
    void startTick(GJBaseGameLayer* layer);
    // A macro's own change.
    void play(GJBaseGameLayer* layer, bool player2, gb::PlayerBox const& box);

    // Gives `player` its size. GD sets the plain one whenever it turns into a
    // wave or a spider, or back.
    void fit(PlayerObject* player);
    // Puts `player` back at the height it's held at, if it is.
    void hold(PlayerObject* player);

    // The mode is Recording or Playing from here on. `newRun`: what's recorded
    // has nothing to do with the macro in memory. `now`: what the macro says
    // its players have where the level is.
    void recordingStarts(bool newRun);
    void playingStarts(gb::PlayerBox const (&now)[2]);
    // A recording goes on from a macro that played up to here.
    void recordingGoesOn(gb::PlayerBox const (&now)[2], gb::PlayerBox const (&start)[2]);
    // This run began with what's set now, whatever was asked for before.
    void runBeginsHere();
    // After a reset to `frame`. `handed`: what the macro's actions up to there
    // say.
    void afterReset(uint32_t frame, gb::PlayerBox const (&handed)[2]);

    // The level closed: nobody is held anymore.
    void levelClosed();
    // GucciBot is about to come out of the game: the players in the level are
    // as GD has them again.
    void letGo();

    // A stretch of the level played on the side and put back (the pathfinder's
    // judge), with the mode Off meanwhile: the players keep what they have
    // now, and the recording or playback around it goes on as it was.
    struct Pinned {
        Pinned();
        ~Pinned();
        Pinned(Pinned const&) = delete;
        Pinned& operator=(Pinned const&) = delete;
    };

} // namespace gucci::playerbox
