#pragma once

// The level's own players moving by the older rules (move.hpp) in place of
// GD's: their step, what they touch and what a click does. GD still draws
// everything, and its own functions show what an orb, a pad or a portal does.
//
// Windows with GD 2.2091 for now; off by default, and a cheat.

#include <functional>
#include <memory>
#include <string>

class PlayerObject;
class PlayLayer;

namespace gucci::legacy {

    // What a macro made with these rules says (GBR6Header::physics).
    constexpr unsigned char kPhysics = 21;
    // Whether this game has them at all.
    bool possible();

    bool on();
    void setOn(bool on);
    // The macro that plays was made with them: on until it's over, unless the
    // switch is on anyway.
    void forMacro(bool needed);

    // It's on, and `player` is one of the open level's two.
    bool moves(PlayerObject* player);

    // What the rules see of the open level, for tests.
    std::string list();
    void setFirstClock(float clock);
    void setScreen(float height);

    // --- The engine ---

    void levelClosed();
    // GD has put the players back at the start, or where a start position is.
    // `midway`: they're anywhere, in an attempt that runs already.
    void startOver(PlayLayer* layer, bool midway = false);
    // The players' step. Player 1's is the whole tick for both; `draw` is
    // GD's own, for what it shows.
    void update(PlayerObject* player, std::function<void()> const& draw);
    // A press or a release, before GD's own.
    void click(PlayerObject* player, bool down);
    // ... and after it, or after anything else of GD's that moved a player.
    void show(PlayerObject* player);

    // For checkpoints: everything the rules know right now.
    struct State;
    std::shared_ptr<State const> keep();
    void goBackTo(std::shared_ptr<State const> const& state);
    // The same one once more, as the last thing in a restart.
    void goBackAgain();

} // namespace gucci::legacy
