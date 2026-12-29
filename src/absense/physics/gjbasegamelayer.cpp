
#include "gjbasegamelayer.hpp"

#include <Geode/Geode.hpp>
#include "core/geode_compat.hpp" // GB_GEODE6

#include "absense/compat/bot.hpp"
#include "absense/trajectory/trajectory.hpp"
#include "absense/world/world.hpp"

#include <algorithm>
#include <cmath>

namespace phys {
cocos2d::CCArray* getGroup(GJBaseGameLayer* pl, int groupID) {
    // i'm too lazy to wait for geode to merge a bindings commit so yea

    if (groupID < 0) groupID = 0;
    if (groupID > 9999) groupID = 9999;

    cocos2d::CCArray* group = pl->m_groups.at(groupID);
    if (!group) {
        group = cocos2d::CCArray::create();
        pl->m_groupDict->setObject(group, groupID);
        pl->m_groups.at(groupID) = group;
    }

    return group;
}

float redirectPlayerForce(PlayerObject* player, float force,
                          float /* forceMod */, float /* forceMin */,
                          float /* forceMax */) {
    // float forceSmaller = force * 0.01745329;
    cocos2d::CCPoint velocityCoords = cocos2d::CCPoint{
        (float)player->m_platformerXVelocity, (float)player->m_yVelocity};

    cocos2d::CCPoint p;

    float idk =
        force * 0.017453292 - atan2f(velocityCoords.y, velocityCoords.x);
    if (idk != 0.0) {
        float v11 = sin(idk);
        float v12 = cos(idk);

        p = cocos2d::CCPoint{
            (float)(velocityCoords.x * v11) - (float)(velocityCoords.y * v12),
            (float)(velocityCoords.x * v12) + (float)(velocityCoords.y * v11)};
    }

    velocityCoords = p;

    // float length = velocityCoords.getLength();
    // if (forceMax > 0.0 && length > forceMax) {

    // }

    if (player->m_isSideways) {
        float x = velocityCoords.x;
        velocityCoords.x = velocityCoords.y;
        velocityCoords.y = x;
    }

    player->m_yVelocity = velocityCoords.y;
    player->m_isAccelerating = true;
    if (player->m_isPlatformer) {
        player->m_platformerXVelocity = velocityCoords.x;
        player->m_affectedByForces = true;
    }

    return player->m_yVelocity;
}

// this function is a nightmare
void teleportPlayer(GJBaseGameLayer* pl, TeleportPortalObject* object,
                    PlayerObject* player) {
    if (!player) {
#if GB_GEODE6
        // GucciBot (lane world2209, 2026-11-24): the game's own fallback, the
        // layer's player 1, as teleportPlayer does it (GD 2.2091 0x315f66:
        // test r8, r8 ; jne ; mov rdi, [rcx + 0xdb8]; GD 2.2081 0x20fdf6 the
        // same with +0xda0). The pointer trick the 2.2081 file keeps below is
        // neither: it lands at layer +0x11b1 there and +0x1291 on 2.2091. The
        // copies' callers pass their own player; only the World's teleport
        // trigger (world/fire.cpp) could pass a null one.
        player = pl->m_player1;
#else
        player = reinterpret_cast<PlayerObject*>(
            reinterpret_cast<uintptr_t>(pl->m_varianceValues.data()) + 0xe5);
#endif
    }
    player->m_wasTeleported = true;
    // A run's movers far from the copy were left behind: the destination and
    // whatever stands there are read at their places for this tick.
    moversCatchUp();

    if (object->m_orangePortal) {
        CCPoint bluePortalStartPos = object->getStartPos();
        CCPoint orangePortalStartPos = object->m_orangePortal->getStartPos();
        object->m_teleportYOffset =
            orangePortalStartPos.y - bluePortalStartPos.y;
    }

    cocos2d::CCPoint playerPos = player->getPosition();
    TeleportPortalObject* destination = object->m_orangePortal;
    if (!destination) {
        int targetGroupID = object->m_targetGroupID;
        if (targetGroupID > 0) {
            // The group's slot, read as it is. getGroup (the game's 0x224280,
            // and the port above) makes and registers an empty array for a
            // group nobody is in, which a run must never do to the real level;
            // a null slot is an empty group, so the pick comes out the same.
            const size_t slot = (size_t)std::min(targetGroupID, 9999);
            cocos2d::CCArray* group = slot < pl->m_groups.size() ? pl->m_groups[slot] : nullptr;
            int groupLength = group ? (int)group->count() : 0;

            float someFloat;

            if (groupLength > 0) {
                if (groupLength == 1) {
                    someFloat = 0.0;
                } else {
                    // The game's pick: the mod's teleportRandomOverride (midhook
                    // at 0x20FEDC) hands teleportPlayer the next value of the
                    // replay system's teleport state, divided by 32767.0
                    // (0x623644). A copy draws from the run's own copy of that
                    // state (the WorldState's seed, or the trajectory's own
                    // while the World is off), which snapshots and kept starts
                    // keep, so the same script always lands at the same target
                    // and the replay state is only ever read.
                    someFloat = world::nextRandom(world::teleportSeed());
                    if (someFloat == 1.0) someFloat = 0.0;
                }

                destination = (TeleportPortalObject*)group->objectAtIndex(
                    (int)(someFloat * groupLength));
            }
        }
    }

    if (destination) {
        CCPoint destinationPos;
        CCPoint portalPos = object->getPosition();
        player->m_lastPortalPos = object->getPosition();
        player->m_lastActivatedPortal = object;
        player->m_fallStartY = 0.0;
        if (object->m_objectID == 0x2eb) {
            float dy = object->m_teleportYOffset;
            portalPos = object->getRealPosition();

            destinationPos =
                cocos2d::CCPoint{player->getPosition().x, portalPos.y + dy};
        } else {
            destinationPos = destination->getPosition();
        }
        if (object->m_saveOffset) {
            portalPos = object->getRealPosition();

            portalPos -= playerPos;
            destinationPos -= portalPos;
        }
        if (object->m_ignoreX) {
            destinationPos.x = playerPos.x;
        }
        if (object->m_ignoreY) {
            destinationPos.y = playerPos.y;
        }
        player->setPosition(destinationPos);
    }

    if (object->m_gravityMode > 0) {
        bool gravity = false;

        if (object->m_gravityMode == 2) {
            gravity = true;
        } else if (object->m_gravityMode == 3) {
            gravity = !player->m_isUpsideDown;
        }

        phys::flipGravity(player, gravity);
    }

    float forceRelated;
    if (destination) {
        float gravityForceMod = 90.0;
        int objectID = object->m_objectID;
        if (objectID == 0x26 || objectID == 0x2eb || objectID == 0x2ed ||
            objectID == 0x810 || objectID == 0xb56) {
            gravityForceMod = 180.0;
        }

        float flipMod = (float)(object->isFlipX() ? 0xb4 : 1);
        forceRelated =
            flipMod + (gravityForceMod - destination->getRotationX());

    } else {
        float flipMod = (float)(object->isFlipX() ? 0xb4 : 1);
        forceRelated = flipMod - object->getRotationX();
    }

    if (object->m_redirectForceEnabled) {
        phys::redirectPlayerForce(
            player, forceRelated, object->m_redirectForceMod,
            object->m_redirectForceMin, object->m_redirectForceMax);
    } else {
        if (object->m_staticForceEnabled) {
            float force = object->m_staticForce;
            if (force == 0.0 && !object->m_staticForceAdditive) {
                player->m_isAccelerating = false;
                player->m_yVelocity = 0.0;
                if (player->m_isPlatformer) {
                    player->m_platformerXVelocity = 0.0;
                    player->m_affectedByForces = false;
                }
            } else {
                float forceMod = forceRelated * 0.01745329;
#ifdef GEODE_IS_WINDOWS
                cocos2d::CCPoint p = cocos2d::ccpForAngle(forceMod);
#else
                cocos2d::CCPoint p = CCPoint{
                    (float)std::cos(((float)forceMod)),
                    (float)std::sin(((float)forceMod)),
                };  // ccpForAngle isn't defined on macOS fsr
#endif

                float length = p.getLength();
                if (length > 0.0) {
                    cocos2d::CCPoint forceVector = p * (force / length);
                    if (player->m_isSideways) {
                        float x = forceVector.x;
                        forceVector.x = forceVector.y;
                        forceVector.y = x;
                    }

                    player->m_isAccelerating = true;
                    double newYVelocity = forceVector.y;
                    if (object->m_staticForceAdditive) {
                        newYVelocity += player->m_yVelocity;
                    }
                    player->m_yVelocity = newYVelocity;
                    if (player->m_isPlatformer) {
                        double newXVelocity = forceVector.x;
                        if (object->m_staticForceAdditive) {
                            newXVelocity += player->m_platformerXVelocity;
                        }
                        player->m_platformerXVelocity = newXVelocity;
                        player->m_affectedByForces = true;
                    }
                }
            }
        }
    }

    if (object->m_snapGround) {
        player->m_lastGroundedPos = player->getPosition();
    }
}

namespace {
constexpr float kFlipSeconds = 0.4f;
constexpr float kFlipRate = 1.2f;  // cocos' ease in and out

float eased(float s) {
    s *= 2.0f;
    return s < 1.0f ? 0.5f * std::pow(s, kFlipRate) : 1.0f - 0.5f * std::pow(2.0f - s, kFlipRate);
}

float uneased(float v) {
    return v < 0.5f ? 0.5f * std::pow(2.0f * v, 1.0f / kFlipRate)
                    : 1.0f - 0.5f * std::pow(2.0f * (1.0f - v), 1.0f / kFlipRate);
}
}  // namespace

void flipScreen(GJBaseGameLayer* pl, bool flipped, bool atOnce) {
    auto& gs = pl->m_gameState;
    if (gs.GB_FIELD(m_unkBool10, m_isFlipped) == flipped) return;
    gs.GB_FIELD(m_unkBool10, m_isFlipped) = flipped;
    float& progress = gs.GB_FIELD(m_levelFlipping, m_levelFlipProgress);
    if (atOnce) {
        progress = flipped ? 1.0f : 0.0f;
    } else {
        if (progress <= 0.0f || progress >= 1.0f) progress = flipped ? 1e-5f : 0.99999f;
        gs.GB_FIELD(m_unkBool12, m_isFlipping) = true;
    }
}

void advanceFlip(GJBaseGameLayer* pl, float seconds) {
    auto& gs = pl->m_gameState;
    float& progress = gs.GB_FIELD(m_levelFlipping, m_levelFlipProgress);
    if (progress <= 0.0f || progress >= 1.0f) return;
    bool const flipped = gs.GB_FIELD(m_unkBool10, m_isFlipped);
    float const s = uneased(flipped ? progress : 1.0f - progress) + seconds / kFlipSeconds;
    if (s >= 1.0f) {
        progress = flipped ? 1.0f : 0.0f;
        gs.GB_FIELD(m_unkBool12, m_isFlipping) = false;
    } else {
        float const v = std::clamp(eased(s), 1e-5f, 0.99999f);
        progress = flipped ? v : 1.0f - v;
    }
}

float drawnX(GJBaseGameLayer* pl, GameObject* object, float playerX) {
    auto const& gs = pl->m_gameState;
    // Where it really is: the copies are ahead of the screen, so what the
    // screen does to it now (the flip, the level's fade-in moves) isn't theirs.
    float const x = object->getRealPosition().x;
    float const progress = gs.GB_FIELD(m_levelFlipping, m_levelFlipProgress);
    if (progress <= 0.0f || progress >= 1.0f) return x;
    float const turned = gs.GB_FIELD(m_unkBool10, m_isFlipped) ? progress : 1.0f - progress;
    float const width = cocos2d::CCDirector::get()->getWinSize().width / std::max(0.01f, gs.m_cameraZoom);
    float const cameraX = playerX + 75.0f - width / 2.0f;
    return x + (width - 2.0f * (x - cameraX)) * turned;
}
}  // namespace phys