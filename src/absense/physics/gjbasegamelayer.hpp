#pragma once

#include <Geode/Geode.hpp>

#include "gravity.hpp"

namespace phys {
cocos2d::CCArray* getGroup(GJBaseGameLayer* pl, int groupID);
float redirectPlayerForce(PlayerObject* player, float force, float forceMod,
                          float forceMin, float forceMax);

// this function is a nightmare
void teleportPlayer(GJBaseGameLayer* pl, TeleportPortalObject* object,
                    PlayerObject* player);

// GucciBot (2026-12-28): a mirror portal turns the screen over in 0.4 s, and
// for that time the game draws every object somewhere else. The physics
// notices it in one place: a cube that lands on the next block is nudged up to
// a unit (two when it's fast) toward where it stood on the last one, going by
// where both blocks are DRAWN (checkSnapJumpToObject), so the other way round
// while the screen turns. Time Machine and The Nightmare: runs that finished in
// the copies died in the game thousands of units later.
void flipScreen(GJBaseGameLayer* pl, bool flipped, bool atOnce);   // toggleFlipped 0x350b00 (2.2091)
void advanceFlip(GJBaseGameLayer* pl, float seconds);              // its tween, once a tick
float drawnX(GJBaseGameLayer* pl, GameObject* object, float playerX);  // screenFlipObject 0x50f1f0
}  // namespace phys