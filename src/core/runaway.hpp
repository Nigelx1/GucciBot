#pragma once

// GucciBot (2026-12-25): the net under a player whose numbers broke.
//
// GD turns the player's position into a place in its list of level sections at
// the top of every tick (updatePlayerCollisionBlocks -> addToSection). With a
// position that isn't a number, is infinite, or is absurdly far out, that
// place is nonsense and the game closes with "vector too long". A tester's
// crash on 2.0.2 was that. Click Between Frames was behind the ones that could
// be explained (GJBaseGameLayer's holdFromCbf), but any mod, or a state put
// back wrong, can do it.
//
// So the two real players are looked at after each of their moves and at the
// top of each tick, before GD uses the position. A broken one gets its last
// good numbers back on the spot, and before the next frame is drawn whatever
// was driving the game (Pathfinder, playback, Calculate, an AI job) is stopped,
// the attempt starts over, and a message says so.
//
// It only reads a few numbers of the real players: a good player isn't
// touched, and the copies a search runs aren't looked at.

#include <Geode/binding/PlayerObject.hpp>

#include <cmath>
#include <string>

class PlayLayer;

namespace gucci::runaway {

    // Far past any level: 100 million units are a million of GD's sections.
    inline constexpr float kFar = 1.0e8f;

    inline bool goodPosition(float x, float y) {
        return std::fabs(x) < kFar && std::fabs(y) < kFar;  // false for a NaN too
    }

    // A player has its position twice, as the game's own number and as the
    // node's, and GD copies one to the other during a tick: both count.
    inline bool good(PlayerObject* p) {
        cocos2d::CCPoint const& node = p->getPosition();
        return goodPosition(p->m_position.x, p->m_position.y) && goodPosition(node.x, node.y) &&
               std::isfinite(p->m_yVelocity) && std::isfinite(p->m_platformerXVelocity);
    }

    // The top of a tick, before GD's step reads the players.
    void tickTop(PlayLayer* pl);
    // Before a real player's move: false when the step's length isn't a
    // number, and the move must be left out. A test's bad numbers go in here
    // and in afterMove.
    bool beforeMove(PlayerObject* p, float& dt);
    // After a real player's move.
    void afterMove(PlayerObject* p);

    // A player broke and serviceFrame hasn't run since.
    bool pending();
    // Once a drawn frame, between updates: stops, starts the attempt over,
    // says so.
    void serviceFrame(PlayLayer* pl);

    // TEST ONLY (gucci_test_set test_break_player): the next tick's player 1
    // gets bad numbers. "" for none; the words are in runaway.cpp.
    bool setTestBreak(std::string const& what);
    std::string const& testBreak();
    // TEST ONLY (test_runaway_net): the net itself, on unless a test turns it
    // off to see what GD does without it.
    extern bool g_on;
    // How often it caught something this launch.
    int caught();

}  // namespace gucci::runaway
