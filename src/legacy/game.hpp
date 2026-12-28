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

    bool on();
    void setOn(bool on);

    // It's on, and `player` is one of the open level's two.
    bool moves(PlayerObject* player);

    // What the rules see of the open level, for tests.
    std::string list();

    // --- The engine ---

    void levelClosed();
    // GD has put the players back at the start, or where a start position is.
    void startOver(PlayLayer* layer);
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

} // namespace gucci::legacy
