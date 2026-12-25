#include "core/GucciBot.hpp"
#include "core/geode_compat.hpp" // GB_FIELD
#include "core/checkpoint_player.hpp"

namespace gucci {

    // A faithful field-for-field port of Silicate's SavedPlayerCheckpoint. Where
    // a storage field name doesn't match the live PlayerObject field it maps to
    // (m_flashRelated<->m_flashDuration, m_gv0096<->m_switchWaveTrailColor,
    // m_unk9e8<->m_dashFireFrame, m_robotHasRun3<->m_robotAnimation1Enabled),
    // that's confirmed intentional upstream, not a typo -- don't "fix" the
    // names to match without re-checking Silicate's own checkpoint.cpp.
    void SavedPlayerCheckpoint::apply(PlayerObject* p) {
        p->setPosition(m_position);
        p->setRotation(m_ccRotation);
        p->m_wasTeleported = m_wasTeleported;
        p->m_fixGravityBug = m_fixGravityBug;
        p->m_reverseSync = m_reverseSync;
        p->m_yVelocityBeforeSlope = m_yVelocityBeforeSlope;
        p->m_dashX = m_dashX;
        p->m_dashY = m_dashY;
        p->m_dashAngle = m_dashAngle;
        p->m_dashStartTime = m_dashStartTime;
        p->m_dashRing = m_dashRing;
        p->m_slopeStartTime = m_slopeStartTime;
        p->m_justPlacedStreak = m_justPlacedStreak;
        p->m_maybeLastGroundObject = m_maybeLastGroundObject;
        p->m_lastCollisionBottom = m_lastCollisionBottom;
        p->m_lastCollisionTop = m_lastCollisionTop;
        p->m_lastCollisionLeft = m_lastCollisionLeft;
        p->m_lastCollisionRight = m_lastCollisionRight;
        p->m_unk50C = m_unk50C;
        p->m_unk510 = m_unk510;
        p->m_currentSlope2 = m_currentSlope2;
        p->m_preLastGroundObject = m_preLastGroundObject;
        p->m_slopeAngle = m_slopeAngle;
        p->m_slopeSlidingMaybeRotated = m_slopeSlidingMaybeRotated;
        p->m_quickCheckpointMode = m_quickCheckpointMode;
        p->m_collidedObject = m_collidedObject;
        p->m_lastGroundObject = m_lastGroundObject;
        p->m_collidingWithLeft = m_collidingWithLeft;
        p->m_collidingWithRight = m_collidingWithRight;
        p->m_maybeSavedPlayerFrame = m_maybeSavedPlayerFrame;
        p->m_scaleXRelated2 = m_scaleXRelated2;
        p->m_groundYVelocity = m_groundYVelocity;
        p->m_yVelocityRelated = m_yVelocityRelated;
        p->m_scaleXRelated3 = m_scaleXRelated3;
        p->m_scaleXRelated4 = m_scaleXRelated4;
        p->m_scaleXRelated5 = m_scaleXRelated5;
        p->m_isCollidingWithSlope = m_isCollidingWithSlope;
        p->m_isBallRotating = m_isBallRotating;
        p->m_unk669 = m_unk669;
        p->m_currentPotentialSlope = m_currentSlope3;
        p->m_currentSlope = m_currentSlope;
        p->unk_584 = unk_584;
        p->m_collidingWithSlopeId = m_collidingWithSlopeId;
        p->m_slopeFlipGravityRelated = m_slopeFlipGravityRelated;
        // m_particleSystems is NOT written back. It is the player's own
        // CCArray, which its destructor walks and releases; Silicate's
        // checkpoint does not carry it at all. Written from a checkpoint of one
        // player onto another -- Absense's look-ahead sets its copies up from
        // the real player this way -- two players owned one array: the first
        // destroyed with the level freed it, the second's destructor walked the
        // freed array and the game crashed leaving the level (Nigel, Xmas
        // Challenge, 2026-09-29: PlayerObject::~PlayerObject -> CCArray::count
        // on m_particleSystems, +0x690). For the same player it is its own
        // pointer anyway.
        p->m_slopeAngleRadians = m_slopeAngleRadians;
        p->m_rotateObjectsRelated = m_rotateObjectsRelated;
        p->m_potentialSlopeMap = m_maybeRotatedObjectsMap;
        p->m_rotationSpeed = m_rotationSpeed;
        p->m_rotateSpeed = m_rotateSpeed;
        p->m_isRotating = m_isRotating;
        p->m_isBallRotating2 = m_isBallRotating2;
        p->m_hasGlow = m_hasGlow;
        p->m_isHidden = m_isHidden;
        p->m_speedMultiplier = m_speedMultiplier;
        p->m_yStart = m_yStart;
        p->m_gravity = m_gravity;
        p->m_trailingParticleLife = m_trailingParticleLife;
        p->m_unk648 = m_unk648;
        p->m_gameModeChangedTime = m_gameModeChangedTime;
        p->m_padRingRelated = m_padRingRelated;
        p->m_maybeReducedEffects = m_maybeReducedEffects;
        p->m_maybeIsFalling = m_maybeIsFalling;
        p->m_shouldTryPlacingCheckpoint = m_shouldTryPlacingCheckpoint;
        p->m_playEffects = m_playEffects;
        p->m_maybeCanRunIntoBlocks = m_maybeCanRunIntoBlocks;
        p->m_hasGroundParticles = m_hasGroundParticles;
        p->m_hasShipParticles = m_hasShipParticles;
        p->m_isOnGround3 = m_isOnGround3;
        p->m_checkpointTimeout = m_checkpointTimeout;
        p->m_lastCheckpointTime = m_lastCheckpointTime;
        p->m_lastJumpTime = m_lastJumpTime;
        p->m_lastFlipTime = m_lastFlipTime;
        p->m_flashTime = m_flashTime;
        p->m_flashDuration = m_flashRelated;
        p->m_flashDelay = m_flashRelated1;
        p->m_lastSpiderFlipTime = m_lastSpiderFlipTime;
        p->m_unkBool5 = m_unkBool5;
        p->m_maybeIsVehicleGlowing = m_maybeIsVehicleGlowing;
        p->m_switchWaveTrailColor = m_gv0096;
        p->m_practiceDeathEffect = m_gv0100;
        p->m_accelerationOrSpeed = m_accelerationOrSpeed;
        p->m_snapDistance = m_snapDistance;
        p->m_ringJumpRelated = m_ringJumpRelated;
        p->GB_FIELD(m_ringRelatedSet, m_usedRings) = m_ringRelatedSet;
        p->m_objectSnappedTo = m_objectSnappedTo;
#if !GB_GD_CHECKPOINT_POLL
        p->m_pendingCheckpoint = m_pendingCheckpoint;
#endif  // else GD's own, which it frees itself: a kept one could be gone (hooks/gd_checkpoints.hpp)
        p->m_onFlyCheckpointTries = m_onFlyCheckpointTries;
        p->m_maybeSpriteRelated = m_maybeSpriteRelated;
        p->m_useLandParticles0 = m_useLandParticles0;
        p->m_landParticlesAngle = m_landParticlesAngle;
        p->m_landParticleRelatedY = m_landParticleRelatedY;
        p->m_playerStreak = m_playerStreak;
        p->m_streakStrokeWidth = m_streakStrokeWidth;
        p->m_disableStreakTint = m_disableStreakTint;
        p->m_alwaysShowStreak = m_alwaysShowStreak;
        p->m_shipStreakType = m_shipStreakType;
        p->m_slopeRotation = m_slopeRotation;
        p->m_currentSlopeYVelocity = m_currentSlopeYVelocity;
        p->m_unk3d0 = m_unk3d0;
        p->m_blackOrbRelated = m_blackOrbRelated;
        p->m_unk3e0 = m_unk3e0;
        p->m_unk3e1 = m_unk3e1;
        p->m_isAccelerating = m_isAccelerating;
        p->m_isCurrentSlopeTop = m_isCurrentSlopeTop;
        p->m_collidedTopMinY = m_collidedTopMinY;
        p->m_collidedBottomMaxY = m_collidedBottomMaxY;
        p->m_collidedLeftMaxX = m_collidedLeftMaxX;
        p->m_collidedRightMinX = m_collidedRightMinX;
        p->m_fadeOutStreak = m_fadeOutStreak;
        p->m_canPlaceCheckpoint = m_canPlaceCheckpoint;
        p->m_hasCustomGlowColor = m_hasCustomGlowColor;
        p->m_maybeIsColliding = m_maybeIsColliding;
        p->m_jumpBuffered = m_jumpBuffered;
        p->m_stateRingJump = m_stateRingJump;
        p->m_wasJumpBuffered = m_wasJumpBuffered;
        p->m_wasRobotJump = m_wasRobotJump;
        p->m_stateJumpBuffered = m_stateJumpBuffered;
        p->m_stateRingJump2 = m_stateRingJump2;
        p->m_touchedRing = m_touchedRing;
        p->m_touchedCustomRing = m_touchedCustomRing;
        p->m_touchedGravityPortal = m_touchedGravityPortal;
        p->m_maybeTouchedBreakableBlock = m_maybeTouchedBreakableBlock;
        p->m_jumpRelatedAC2 = m_jumpRelatedAC2;
        p->m_touchedPad = m_touchedPad;
        p->m_yVelocity = m_yVelocity;
        p->m_fallSpeed = m_fallSpeed;
        p->m_isOnSlope = m_isOnSlope;
        p->m_wasOnSlope = m_wasOnSlope;
        p->m_slopeVelocity = m_slopeVelocity;
        p->m_maybeUpsideDownSlope = m_maybeUpsideDownSlope;
        p->m_isShip = m_isShip;
        p->m_isBird = m_isBird;
        p->m_isBall = m_isBall;
        p->m_isDart = m_isDart;
        p->m_isRobot = m_isRobot;
        p->m_isSpider = m_isSpider;
        p->m_isUpsideDown = m_isUpsideDown;
        p->m_isDead = m_isDead;
        p->m_isOnGround = m_isOnGround;
        p->m_isGoingLeft = m_isGoingLeft;
        p->m_isSideways = m_isSideways;
        p->m_isSwing = m_isSwing;
        p->m_reverseRelated = m_reverseRelated;
        p->m_maybeReverseSpeed = m_maybeReverseSpeed;
        p->m_maybeReverseAcceleration = m_maybeReverseAcceleration;
        p->m_xVelocityRelated2 = m_xVelocityRelated2;
        p->m_isDashing = m_isDashing;
        p->m_dashFireFrame = m_unk9e8;
        p->m_groundObjectMaterial = m_groundObjectMaterial;
        p->m_vehicleSize = m_vehicleSize;
        p->m_playerSpeed = m_playerSpeed;
        p->m_shipRotation = m_shipRotation;
        p->m_lastPortalPos = m_lastPortalPos;
        p->m_unkUnused3 = m_unkUnused3;
        p->m_isOnGround2 = m_isOnGround2;
        p->m_lastLandTime = m_lastLandTime;
        p->m_platformerVelocityRelated = m_platformerVelocityRelated;
        p->m_maybeIsBoosted = m_maybeIsBoosted;
        p->m_scaleXRelatedTime = m_scaleXRelatedTime;
        p->m_decreaseBoostSlide = m_decreaseBoostSlide;
        p->m_unkA29 = m_unkA29;
        p->m_isLocked = m_isLocked;
        p->m_controlsDisabled = m_controlsDisabled;
        p->m_lastGroundedPos = m_lastGroundedPos;

        p->m_touchingRings->removeAllObjects();
        for (auto& ring : m_touchingRings) {
            p->m_touchingRings->addObject(ring);
        }

        p->m_touchedRings = m_touchedRings;
        p->m_lastActivatedPortal = m_lastActivatedPortal;
        p->m_hasEverJumped = m_hasEverJumped;
        p->m_hasEverHitRing = m_ringOrStreakRelated;
        p->m_position = m_position;
        p->m_isSecondPlayer = m_isSecondPlayer;
        p->m_unkA99 = m_unkA99;
        p->m_totalTime = m_totalTime;
        p->m_isBeingSpawnedByDualPortal = m_isBeingSpawnedByDualPortal;
        p->m_audioScale = m_unkAAC;
        p->m_unkAngle1 = m_unkAngle1;
        p->m_yVelocityRelated3 = m_yVelocityRelated3;
        p->m_defaultMiniIcon = m_gamevar0060;
        p->m_swapColors = m_swapColors;
        p->m_switchDashFireColor = m_gamevar0062;
        p->m_followRelated = m_followRelated;
        p->m_playerFollowFloats = m_playerFollowFloats;
        p->m_unk838 = m_unk838;
        p->m_stateOnGround = m_stateOnGround;
        p->m_stateUnk = m_stateUnk;
#if !GB_G6_NEWER_BINDINGS  // gone from PlayerObject there (geode_compat.hpp)
        p->m_stateNoStickX = m_stateNoStickX;
        p->m_stateNoStickY = m_stateNoStickY;
        p->m_stateUnk2 = m_stateUnk2;
#endif
        p->m_stateBoostX = m_stateBoostX;
        p->m_stateBoostY = m_stateBoostY;
        p->m_maybeStateForce2 = m_maybeStateForce2;
        p->m_stateScale = m_stateScale;
        p->m_platformerXVelocity = m_platformerXVelocity;
        p->m_holdingRight = m_holdingRight;
        p->m_holdingLeft = m_holdingLeft;
        p->m_leftPressedFirst = m_leftPressedFirst;
        p->m_scaleXRelated = m_scaleXRelated;
        p->m_maybeHasStopped = m_maybeHasStopped;
        p->m_xVelocityRelated = m_xVelocityRelated;
        p->m_maybeGoingCorrectSlopeDirection = m_maybeGoingCorrectSlopeDirection;
        p->m_isSliding = m_isSliding;
        p->m_maybeSlopeForce = m_maybeSlopeForce;
        p->m_isOnIce = m_isOnIce;
        p->m_physDeltaRelated = m_physDeltaRelated;
        p->m_isOnGround4 = m_isOnGround4;
#if GB_G6_NEWER_BINDINGS
        p->m_wasCollidingTopOrBottom = m_wasCollidingTopOrBottom;
#endif
        p->m_maybeSlidingTime = m_maybeSlidingTime;
        p->m_maybeSlidingStartTime = m_maybeSlidingStartTime;
        p->m_changedDirectionsTime = m_changedDirectionsTime;
        p->m_slopeEndTime = m_slopeEndTime;
        p->m_isMoving = m_isMoving;
        p->m_platformerMovingLeft = m_platformerMovingLeft;
        p->m_platformerMovingRight = m_platformerMovingRight;
        p->m_isSlidingRight = m_isSlidingRight;
        p->m_maybeChangedDirectionAngle = m_maybeChangedDirectionAngle;
        p->m_unkUnused2 = m_unkUnused2;
        p->m_isPlatformer = m_isPlatformer;
        p->m_stateNoAutoJump = m_stateNoAutoJump;
        p->m_stateDartSlide = m_stateDartSlide;
        p->m_stateHitHead = m_stateHitHead;
        p->m_stateFlipGravity = m_stateFlipGravity;
        p->m_gravityMod = m_gravityMod;
        p->m_stateForce = m_stateForce;
        p->m_stateForceVector = m_stateForceVector;
        p->m_affectedByForces = m_affectedByForces;
        p->GB_FIELD(m_jumpPadRelated, m_touchedForceIds) = m_jumpPadRelated;
        p->m_somethingPlayerSpeedTime = m_somethingPlayerSpeedTime;
        p->m_playerSpeedAC = m_playerSpeedAC;
        p->m_fixRobotJump = m_fixRobotJump;
        p->m_holdingButtons = m_holdingButtons;
        p->m_inputsLocked = m_inputsLocked;
        p->m_gv0123 = m_gv0123;
        p->m_iconRequestID = m_iconRequestID;
        p->m_unkUnused = m_unkUnused;
        p->m_isOutOfBounds = m_isOutOfBounds;
        p->m_fallStartY = m_fallStartY;
        p->m_disablePlayerSqueeze = m_disablePlayerSqueeze;
        p->m_robotAnimation1Enabled = m_robotHasRun3;
        p->m_robotAnimation2Enabled = m_robotHasRun2;
        p->m_spiderAnimationEnabled = m_item20;
        p->m_ignoreDamage = m_ignoreDamage;
        p->m_enable22Changes = m_enable22Changes;

        p->m_jumpBuffered = m_jumpBuffered;
        p->m_wasJumpBuffered = m_wasJumpBuffered;
        p->m_stateJumpBuffered = m_stateJumpBuffered;
    }

    SavedPlayerCheckpoint SavedPlayerCheckpoint::create(PlayerObject* p) {
        SavedPlayerCheckpoint c;
        // Declared here since the original port and never written until now,
        // so it read (0,0) forever. Nothing restores from it -- Silicate keeps
        // it as a diagnostic too -- but anticroom's analyzer prints it to check
        // where a restore landed, and a zero made that warning fire on every
        // single restore while claiming the checkpoint held the origin.
        c.m_ccPosition = p->getPosition();
        c.m_ccRotation = p->getRotation();
        c.m_mainLayer = p->m_mainLayer;
        c.m_wasTeleported = p->m_wasTeleported;
        c.m_fixGravityBug = p->m_fixGravityBug;
        c.m_reverseSync = p->m_reverseSync;
        c.m_yVelocityBeforeSlope = p->m_yVelocityBeforeSlope;
        c.m_dashX = p->m_dashX;
        c.m_dashY = p->m_dashY;
        c.m_dashAngle = p->m_dashAngle;
        c.m_dashStartTime = p->m_dashStartTime;
        c.m_dashRing = p->m_dashRing;
        c.m_slopeStartTime = p->m_slopeStartTime;
        c.m_justPlacedStreak = p->m_justPlacedStreak;
        c.m_maybeLastGroundObject = p->m_maybeLastGroundObject;
        c.m_lastCollisionBottom = p->m_lastCollisionBottom;
        c.m_lastCollisionTop = p->m_lastCollisionTop;
        c.m_lastCollisionLeft = p->m_lastCollisionLeft;
        c.m_lastCollisionRight = p->m_lastCollisionRight;
        c.m_unk50C = p->m_unk50C;
        c.m_unk510 = p->m_unk510;
        c.m_currentSlope2 = p->m_currentSlope2;
        c.m_preLastGroundObject = p->m_preLastGroundObject;
        c.m_slopeAngle = p->m_slopeAngle;
        c.m_slopeSlidingMaybeRotated = p->m_slopeSlidingMaybeRotated;
        c.m_quickCheckpointMode = p->m_quickCheckpointMode;
        c.m_collidedObject = p->m_collidedObject;
        c.m_lastGroundObject = p->m_lastGroundObject;
        c.m_collidingWithLeft = p->m_collidingWithLeft;
        c.m_collidingWithRight = p->m_collidingWithRight;
        c.m_maybeSavedPlayerFrame = p->m_maybeSavedPlayerFrame;
        c.m_scaleXRelated2 = p->m_scaleXRelated2;
        c.m_groundYVelocity = p->m_groundYVelocity;
        c.m_yVelocityRelated = p->m_yVelocityRelated;
        c.m_scaleXRelated3 = p->m_scaleXRelated3;
        c.m_scaleXRelated4 = p->m_scaleXRelated4;
        c.m_scaleXRelated5 = p->m_scaleXRelated5;
        c.m_isCollidingWithSlope = p->m_isCollidingWithSlope;
        c.m_isBallRotating = p->m_isBallRotating;
        c.m_unk669 = p->m_unk669;
        c.m_currentSlope3 = p->m_currentPotentialSlope;
        c.m_currentSlope = p->m_currentSlope;
        c.unk_584 = p->unk_584;
        c.m_collidingWithSlopeId = p->m_collidingWithSlopeId;
        c.m_slopeFlipGravityRelated = p->m_slopeFlipGravityRelated;
        c.m_particleSystems = p->m_particleSystems;
        c.m_slopeAngleRadians = p->m_slopeAngleRadians;
        c.m_rotateObjectsRelated = p->m_rotateObjectsRelated;
        c.m_maybeRotatedObjectsMap = p->m_potentialSlopeMap;
        c.m_rotationSpeed = p->m_rotationSpeed;
        c.m_rotateSpeed = p->m_rotateSpeed;
        c.m_isRotating = p->m_isRotating;
        c.m_isBallRotating2 = p->m_isBallRotating2;
        c.m_hasGlow = p->m_hasGlow;
        c.m_isHidden = p->m_isHidden;
        c.m_speedMultiplier = p->m_speedMultiplier;
        c.m_yStart = p->m_yStart;
        c.m_gravity = p->m_gravity;
        c.m_trailingParticleLife = p->m_trailingParticleLife;
        c.m_unk648 = p->m_unk648;
        c.m_gameModeChangedTime = p->m_gameModeChangedTime;
        c.m_padRingRelated = p->m_padRingRelated;
        c.m_maybeReducedEffects = p->m_maybeReducedEffects;
        c.m_maybeIsFalling = p->m_maybeIsFalling;
        c.m_shouldTryPlacingCheckpoint = p->m_shouldTryPlacingCheckpoint;
        c.m_playEffects = p->m_playEffects;
        c.m_maybeCanRunIntoBlocks = p->m_maybeCanRunIntoBlocks;
        c.m_hasGroundParticles = p->m_hasGroundParticles;
        c.m_hasShipParticles = p->m_hasShipParticles;
        c.m_isOnGround3 = p->m_isOnGround3;
        c.m_checkpointTimeout = p->m_checkpointTimeout;
        c.m_lastCheckpointTime = p->m_lastCheckpointTime;
        c.m_lastJumpTime = p->m_lastJumpTime;
        c.m_lastFlipTime = p->m_lastFlipTime;
        c.m_flashTime = p->m_flashTime;
        c.m_flashRelated = p->m_flashDuration;
        c.m_flashRelated1 = p->m_flashDelay;
        c.m_lastSpiderFlipTime = p->m_lastSpiderFlipTime;
        c.m_unkBool5 = p->m_unkBool5;
        c.m_maybeIsVehicleGlowing = p->m_maybeIsVehicleGlowing;
        c.m_gv0096 = p->m_switchWaveTrailColor;
        c.m_gv0100 = p->m_practiceDeathEffect;
        c.m_accelerationOrSpeed = p->m_accelerationOrSpeed;
        c.m_snapDistance = p->m_snapDistance;
        c.m_ringJumpRelated = p->m_ringJumpRelated;
        c.m_ringRelatedSet = p->GB_FIELD(m_ringRelatedSet, m_usedRings);
        c.m_objectSnappedTo = p->m_objectSnappedTo;
        c.m_pendingCheckpoint = p->m_pendingCheckpoint;
        c.m_onFlyCheckpointTries = p->m_onFlyCheckpointTries;
        c.m_maybeSpriteRelated = p->m_maybeSpriteRelated;
        c.m_useLandParticles0 = p->m_useLandParticles0;
        c.m_landParticlesAngle = p->m_landParticlesAngle;
        c.m_landParticleRelatedY = p->m_landParticleRelatedY;
        c.m_playerStreak = p->m_playerStreak;
        c.m_streakStrokeWidth = p->m_streakStrokeWidth;
        c.m_disableStreakTint = p->m_disableStreakTint;
        c.m_alwaysShowStreak = p->m_alwaysShowStreak;
        c.m_shipStreakType = p->m_shipStreakType;
        c.m_slopeRotation = p->m_slopeRotation;
        c.m_currentSlopeYVelocity = p->m_currentSlopeYVelocity;
        c.m_unk3d0 = p->m_unk3d0;
        c.m_blackOrbRelated = p->m_blackOrbRelated;
        c.m_unk3e0 = p->m_unk3e0;
        c.m_unk3e1 = p->m_unk3e1;
        c.m_isAccelerating = p->m_isAccelerating;
        c.m_isCurrentSlopeTop = p->m_isCurrentSlopeTop;
        c.m_collidedTopMinY = p->m_collidedTopMinY;
        c.m_collidedBottomMaxY = p->m_collidedBottomMaxY;
        c.m_collidedLeftMaxX = p->m_collidedLeftMaxX;
        c.m_collidedRightMinX = p->m_collidedRightMinX;
        c.m_fadeOutStreak = p->m_fadeOutStreak;
        c.m_canPlaceCheckpoint = p->m_canPlaceCheckpoint;
        c.m_hasCustomGlowColor = p->m_hasCustomGlowColor;
        c.m_maybeIsColliding = p->m_maybeIsColliding;
        c.m_jumpBuffered = p->m_jumpBuffered;
        c.m_stateRingJump = p->m_stateRingJump;
        c.m_wasJumpBuffered = p->m_wasJumpBuffered;
        c.m_wasRobotJump = p->m_wasRobotJump;
        c.m_stateJumpBuffered = p->m_stateJumpBuffered;
        c.m_stateRingJump2 = p->m_stateRingJump2;
        c.m_touchedRing = p->m_touchedRing;
        c.m_touchedCustomRing = p->m_touchedCustomRing;
        c.m_touchedGravityPortal = p->m_touchedGravityPortal;
        c.m_maybeTouchedBreakableBlock = p->m_maybeTouchedBreakableBlock;
        c.m_jumpRelatedAC2 = p->m_jumpRelatedAC2;
        c.m_touchedPad = p->m_touchedPad;
        c.m_yVelocity = p->m_yVelocity;
        c.m_fallSpeed = p->m_fallSpeed;
        c.m_isOnSlope = p->m_isOnSlope;
        c.m_wasOnSlope = p->m_wasOnSlope;
        c.m_slopeVelocity = p->m_slopeVelocity;
        c.m_maybeUpsideDownSlope = p->m_maybeUpsideDownSlope;
        c.m_isShip = p->m_isShip;
        c.m_isBird = p->m_isBird;
        c.m_isBall = p->m_isBall;
        c.m_isDart = p->m_isDart;
        c.m_isRobot = p->m_isRobot;
        c.m_isSpider = p->m_isSpider;
        c.m_isUpsideDown = p->m_isUpsideDown;
        c.m_isDead = p->m_isDead;
        c.m_isOnGround = p->m_isOnGround;
        c.m_isGoingLeft = p->m_isGoingLeft;
        c.m_isSideways = p->m_isSideways;
        c.m_isSwing = p->m_isSwing;
        c.m_reverseRelated = p->m_reverseRelated;
        c.m_maybeReverseSpeed = p->m_maybeReverseSpeed;
        c.m_maybeReverseAcceleration = p->m_maybeReverseAcceleration;
        c.m_xVelocityRelated2 = p->m_xVelocityRelated2;
        c.m_isDashing = p->m_isDashing;
        c.m_unk9e8 = p->m_dashFireFrame;
        c.m_groundObjectMaterial = p->m_groundObjectMaterial;
        c.m_vehicleSize = p->m_vehicleSize;
        c.m_playerSpeed = p->m_playerSpeed;
        c.m_shipRotation = p->m_shipRotation;
        c.m_lastPortalPos = p->m_lastPortalPos;
        c.m_unkUnused3 = p->m_unkUnused3;
        c.m_isOnGround2 = p->m_isOnGround2;
        c.m_lastLandTime = p->m_lastLandTime;
        c.m_platformerVelocityRelated = p->m_platformerVelocityRelated;
        c.m_maybeIsBoosted = p->m_maybeIsBoosted;
        c.m_scaleXRelatedTime = p->m_scaleXRelatedTime;
        c.m_decreaseBoostSlide = p->m_decreaseBoostSlide;
        c.m_unkA29 = p->m_unkA29;
        c.m_isLocked = p->m_isLocked;
        c.m_controlsDisabled = p->m_controlsDisabled;
        c.m_lastGroundedPos = p->m_lastGroundedPos;

        for (unsigned int i = 0; i < p->m_touchingRings->count(); i++) {
            c.m_touchingRings.push_back(p->m_touchingRings->objectAtIndex(i));
        }

        c.m_touchedRings = p->m_touchedRings;
        c.m_lastActivatedPortal = p->m_lastActivatedPortal;
        c.m_hasEverJumped = p->m_hasEverJumped;
        c.m_ringOrStreakRelated = p->m_hasEverHitRing;
        c.m_position = p->m_position;
        c.m_isSecondPlayer = p->m_isSecondPlayer;
        c.m_unkA99 = p->m_unkA99;
        c.m_totalTime = p->m_totalTime;
        c.m_isBeingSpawnedByDualPortal = p->m_isBeingSpawnedByDualPortal;
        c.m_unkAAC = p->m_audioScale;
        c.m_unkAngle1 = p->m_unkAngle1;
        c.m_yVelocityRelated3 = p->m_yVelocityRelated3;
        c.m_gamevar0060 = p->m_defaultMiniIcon;
        c.m_swapColors = p->m_swapColors;
        c.m_gamevar0062 = p->m_switchDashFireColor;
        c.m_followRelated = p->m_followRelated;
        c.m_playerFollowFloats = p->m_playerFollowFloats;
        c.m_unk838 = p->m_unk838;
        c.m_stateOnGround = p->m_stateOnGround;
        c.m_stateUnk = p->m_stateUnk;
#if !GB_G6_NEWER_BINDINGS
        c.m_stateNoStickX = p->m_stateNoStickX;
        c.m_stateNoStickY = p->m_stateNoStickY;
        c.m_stateUnk2 = p->m_stateUnk2;
#endif
        c.m_stateBoostX = p->m_stateBoostX;
        c.m_stateBoostY = p->m_stateBoostY;
        c.m_maybeStateForce2 = p->m_maybeStateForce2;
        c.m_stateScale = p->m_stateScale;
        c.m_platformerXVelocity = p->m_platformerXVelocity;
        c.m_holdingRight = p->m_holdingRight;
        c.m_holdingLeft = p->m_holdingLeft;
        c.m_leftPressedFirst = p->m_leftPressedFirst;
        c.m_scaleXRelated = p->m_scaleXRelated;
        c.m_maybeHasStopped = p->m_maybeHasStopped;
        c.m_xVelocityRelated = p->m_xVelocityRelated;
        c.m_maybeGoingCorrectSlopeDirection = p->m_maybeGoingCorrectSlopeDirection;
        c.m_isSliding = p->m_isSliding;
        c.m_maybeSlopeForce = p->m_maybeSlopeForce;
        c.m_isOnIce = p->m_isOnIce;
        c.m_physDeltaRelated = p->m_physDeltaRelated;
        c.m_isOnGround4 = p->m_isOnGround4;
#if GB_G6_NEWER_BINDINGS
        c.m_wasCollidingTopOrBottom = p->m_wasCollidingTopOrBottom;
#endif
        c.m_maybeSlidingTime = p->m_maybeSlidingTime;
        c.m_maybeSlidingStartTime = p->m_maybeSlidingStartTime;
        c.m_changedDirectionsTime = p->m_changedDirectionsTime;
        c.m_slopeEndTime = p->m_slopeEndTime;
        c.m_isMoving = p->m_isMoving;
        c.m_platformerMovingLeft = p->m_platformerMovingLeft;
        c.m_platformerMovingRight = p->m_platformerMovingRight;
        c.m_isSlidingRight = p->m_isSlidingRight;
        c.m_maybeChangedDirectionAngle = p->m_maybeChangedDirectionAngle;
        c.m_unkUnused2 = p->m_unkUnused2;
        c.m_isPlatformer = p->m_isPlatformer;
        c.m_stateNoAutoJump = p->m_stateNoAutoJump;
        c.m_stateDartSlide = p->m_stateDartSlide;
        c.m_stateHitHead = p->m_stateHitHead;
        c.m_stateFlipGravity = p->m_stateFlipGravity;
        c.m_gravityMod = p->m_gravityMod;
        c.m_stateForce = p->m_stateForce;
        c.m_stateForceVector = p->m_stateForceVector;
        c.m_affectedByForces = p->m_affectedByForces;
        c.m_jumpPadRelated = p->GB_FIELD(m_jumpPadRelated, m_touchedForceIds);
        c.m_somethingPlayerSpeedTime = p->m_somethingPlayerSpeedTime;
        c.m_playerSpeedAC = p->m_playerSpeedAC;
        c.m_fixRobotJump = p->m_fixRobotJump;
        c.m_holdingButtons = p->m_holdingButtons;
        c.m_inputsLocked = p->m_inputsLocked;
        c.m_gv0123 = p->m_gv0123;
        c.m_iconRequestID = p->m_iconRequestID;
        c.m_unkUnused = p->m_unkUnused;
        c.m_isOutOfBounds = p->m_isOutOfBounds;
        c.m_fallStartY = p->m_fallStartY;
        c.m_disablePlayerSqueeze = p->m_disablePlayerSqueeze;
        c.m_robotHasRun3 = p->m_robotAnimation1Enabled;
        c.m_robotHasRun2 = p->m_robotAnimation2Enabled;
        c.m_item20 = p->m_spiderAnimationEnabled;
        c.m_ignoreDamage = p->m_ignoreDamage;
        c.m_enable22Changes = p->m_enable22Changes;

        c.m_jumpBuffered = p->m_jumpBuffered;
        c.m_wasJumpBuffered = p->m_wasJumpBuffered;
        c.m_stateJumpBuffered = p->m_stateJumpBuffered;

        return c;
    }

} // namespace gucci
