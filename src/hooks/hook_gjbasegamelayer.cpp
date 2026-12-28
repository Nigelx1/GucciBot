#include "core/GucciBot.hpp"
#include "analysis/trajectory.hpp"
#include "audio/playsound.hpp"
#include "trainers/calibration.hpp"
#include "trainers/click_indicators.hpp"
#include "hacks/autoclicker.hpp"
#include "hacks/cps.hpp"
#include "hacks/indicator.hpp"
#include "hacks/player_box.hpp"
#include "legacy/game.hpp"
#include "hooks/util_midhook.hpp"
#include "trainers/jupiterghost.hpp"
#include "trainers/trainerghost.hpp"
#include "trainers/trainer_core.hpp"
#include "render/renderer.hpp"
#if GB_RAW_SITES
#include <safetyhook.hpp>
#endif
#include "core/gd_addresses.hpp"
#include "core/tick2209.hpp"

#include <array>

#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include "hooks/gd_checkpoints.hpp"
#include "hooks/pause_hold.hpp"
#include <Geode/modify/GJEffectManager.hpp>
#include <Geode/modify/ShaderLayer.hpp>
#include <Geode/binding/ColorAction.hpp>
#include <Geode/binding/GJGroundLayer.hpp>

#include "analysis/ac/cbf.hpp"
#include "analysis/ac/framewindow.hpp"
#include "trailbuf/trailbuf.hpp"
#include "absense/pathfinder/pathfinder.hpp"
#include "replay/scbf_input.hpp"
#include "absense/compat/bot.hpp"
#include "absense/pathfinder/pathfinder.hpp"
#include "absense/trajectory/trajectory.hpp"
#include "absense/world/world.hpp"

using namespace geode::prelude;

using namespace gucci;

// Congregation slope diagnostic, see engine_updater.cpp.
namespace gucci::slopediag {
    extern int g_checkCalls;
    extern int g_postCalls;
    void log(std::string const& line);
}

// Set while the game works through a queue processQueuedButtons has already
// recorded (saveQueuedButtons): the handleButton calls inside it are those same
// presses, and recording them again duplicated every tick with more than one
// (see handleButton).
static bool s_queueRecorded = false;

#if GB_RAW_SITES // Windows midhooks: GD 2.2081, and 2.2091 (core/platform.hpp)
static void shakeRandomOverride(SafetyHookContext& ctx) {
    uint64_t& state = GucciEngine::get()->replay.m_shakeRandomState;
    state = (int)((214013 * state + 2531011) >> 16) & 0x7FFF;
    ctx.rax = (uintptr_t)state;
    // Skip the rand() call this sits on, as Silicate does. Without this the
    // call still ran after the hook: it overwrote rax with GD's own rand()
    // (so shake was never seeded) and advanced GD's global random state as a
    // side effect.
    ctx.rip += 6;
}
#endif

// ENGINE_AUDIT §1.4. The teleport trigger's random pick, from the macro's
// seeded teleport state instead of GD's rand(). m_teleportRandomState was
// stored and restored with checkpoints and reseeded every attempt, but the
// hook that reads it was never installed. This one sits after the call (no
// rip skip) -- Silicate's placement. Off Windows hooks/portable_teleport.cpp
// makes the same pick from the same state (core/teleport_pick.hpp): keep the
// two in step.
#if GB_RAW_SITES // Windows midhooks: GD 2.2081, and 2.2091 (core/platform.hpp)
static void teleportRandomOverride(SafetyHookContext& ctx) {
    uint64_t& state = GucciEngine::get()->replay.m_teleportRandomState;
    state = (int)((214013 * state + 2531011) >> 16) & 0x7FFF;
    ctx.rax = (uintptr_t)state;
}
#endif

#if GB_NATIVE_ENGINE // Windows midhooks and raw addresses (core/platform.hpp)
static void overrideCheckpointPlacement(SafetyHookContext& ctx) {
    ctx.rip += 5;
    auto* pl = PlayLayer::get();
    if (!pl)
        return;
    // anticroom: while Calculate walks you back after a Test, it places your
    // checkpoints itself at the frames they were at. One from the key in the
    // middle of that would throw off its count and land somewhere you never
    // put one.
    if (::Bot::get()->frameWindow().returning())
        return;
    pl->queueCheckpoint();
}
#endif

class $modify(GB7GJBaseGameLayer, GJBaseGameLayer) {
    struct Fields {
        struct PlayerState {
            float m_rotation = 0.f;
            void save(PlayerObject* p) {
                if (p)
                    m_rotation = p->getRotation();
            }
            void load(PlayerObject* p) {
                if (p)
                    p->setRotation(m_rotation);
            }
        };
        struct GroundState {
            cocos2d::CCPoint p1, p2;
            void save(GJGroundLayer* g) {
                if (!g || !g->m_ground1Sprite)
                    return;
                p1 = g->m_ground1Sprite->getPosition();
                if (g->m_ground2Sprite)
                    p2 = g->m_ground2Sprite->getPosition();
            }
            void load(GJGroundLayer* g) {
                if (!g || !g->m_ground1Sprite)
                    return;
                g->m_ground1Sprite->setPosition(p1);
                if (g->m_ground2Sprite)
                    g->m_ground2Sprite->setPosition(p2);
            }
        };
        GJGameState m_lastGameState;
        PlayerState m_lastP1, m_lastP2;
        GroundState m_lastGround, m_lastGround2;

        // Frame Extrapolation moves the players to an in-between point for
        // drawing. loadActualState puts them back before real physics runs --
        // but only if no level reset happened in between. A reset rebuilds the
        // player from scratch; restoring the pre-reset rotation, game state
        // and ground on top of it would drag the old attempt into the new one.
        bool m_undoPending = false;
        uint32_t m_undoResets = 0;

        // Input FPS: presses queued on a tick that is not an input tick wait
        // here for the next one.
        std::vector<PlayerButtonCommand> m_heldInputs;
        uint32_t m_heldAt = 0;

        // Clicks kept from Click Between Frames until the tick (holdFromCbf),
        // and the drawn frame it was last asked in.
        std::vector<PlayerButtonCommand> m_heldFromCbf;
        unsigned m_cbfFrame = 0;

        // A pause while recording (hooks/pause_hold.hpp): the clicks still
        // waiting for their tick, kept from GD's pauseGame; how many events at
        // the front of the queue are those and the pause's let-go; whether
        // that let-go still waits for a tick; and the key-ups it left with
        // nothing to let go of.
        std::vector<PlayerButtonCommand> m_waitingAtPause;
        size_t m_fromPause = 0;
        bool m_letGoWaits = false;
        pausehold::LateKeyUps m_lateKeyUps;

        // Black orb double click (hacks/autoclicker.hpp), recording: the sides
        // whose click this tick already counted twice.
        std::array<bool, 2> m_doubled{};
    };

    static void onModify(auto& self) {
        (void)self.setHookPriorityPre("GJBaseGameLayer::handleButton", Priority::Last);
    }

    void storeActualState() {
        m_fields->m_lastP1.save(m_player1);
        m_fields->m_lastP2.save(m_player2);
        m_fields->m_lastGameState = m_gameState;
        m_fields->m_lastGround.save(m_groundLayer);
        m_fields->m_lastGround2.save(m_groundLayer2);
    }

    void loadActualState() {
        bool const undo = m_fields->m_undoPending &&
                          m_fields->m_undoResets == GucciEngine::get()->updater.m_resetCount;
        m_fields->m_undoPending = false;
        if (!undo)
            return;
        // GucciBot (2026-12-22): Edit Area Fade and Tint changes keep their
        // clocks in the game state, and updateVisibility gave those the part
        // of this tick the frames before it were drawn ahead (drawn_time.hpp),
        // so the tick only brings the rest. Put back with everything else they
        // lost that part: at 0.2x (240 TPS, 360 FPS) a 1-second fade took 7 of
        // the level's. Between ticks only updateVisibility touches these two.
        auto& last = m_fields->m_lastGameState;
        last.m_fadeEffectInstances = m_gameState.m_fadeEffectInstances;
        last.m_tintEffectInstances = m_gameState.m_tintEffectInstances;
        // GucciBot (2026-12-22): nor GD's own note of the speed it last set.
        // Pausing sets 1x, and the first tick after it sets the level's speed
        // again only when the note differs from it. Put back from before the
        // pause, the note said the level's speed was still set: a pause in a
        // half-speed part left the level at 1x until the next Time Warp.
        last.m_timeWarpRelated = m_gameState.m_timeWarpRelated;
        m_gameState = last;
        m_fields->m_lastP1.load(m_player1);
        m_fields->m_lastP2.load(m_player2);
        m_fields->m_lastGround.load(m_groundLayer);
        m_fields->m_lastGround2.load(m_groundLayer2);
    }

    bool shouldExtrapolate() const {
        return GucciEngine::get()->updater.estimatedStepCount == 0;
    }

    // Frame Extrapolation, as Silicate does it. On a drawn frame where no
    // physics step is due, predict each player one step ahead and draw them at
    // the in-between point, so motion stays smooth when the frame rate is
    // above the tick rate.
    //
    // Before 2026-09-26 this computed that in-between point and threw it away
    // -- `(void)framePos;` -- so the setting only refreshed the camera. The
    // position half of the feature was never ported.
    //
    // Only the DRAWN position moves (setPosition). The physics position,
    // m_position, is untouched, and loadActualState restores rotation, game
    // state and ground before the next real step.
    void extrapolateVisualUpdates(float dt) {
        auto& upd = GucciEngine::get()->updater;
        m_player1->setRotation(m_fields->m_lastP1.m_rotation);
        m_player2->setRotation(m_fields->m_lastP2.m_rotation);

        auto* pl = PlayLayer::get();
        auto& traj = TrajectoryPredictionService::get();
        cocos2d::CCPoint next1, next2;
        float rot1 = 0.f, rot2 = 0.f;
        // Hold or release to match what the real player is doing, so the
        // prediction follows the same input the next real step will see.
        bool const have1 =
            pl && traj.predictStep(pl, m_player1, m_player1->m_jumpBuffered, next1, rot1);
        bool const have2 =
            pl && traj.predictStep(pl, m_player2, m_player2->m_jumpBuffered, next2, rot2);

        // How far into the next tick this drawn frame is: 0.5 is halfway.
        // GucciBot (2026-12-21): of the tick slow motion shortened, which is
        // what waits here. Held against a full one, a half-speed part drew the
        // player half as far as it should be, and the next tick jumped.
        float framePos = std::clamp(
            static_cast<float>(upd.m_tpsOverflow / upd.getTickTime()), 0.f, 1.f);
        if (!std::isfinite(framePos))
            framePos = 0.f;

        m_fields->m_undoPending = true;
        m_fields->m_undoResets = upd.m_resetCount;

        if (have1) {
            m_player1->setPosition(next1 * framePos + m_player1->m_position * (1.f - framePos));
            m_player1->setRotation(rot1 * framePos +
                                   m_fields->m_lastP1.m_rotation * (1.f - framePos));
        }
        if (have2) {
            m_player2->setPosition(next2 * framePos + m_player2->m_position * (1.f - framePos));
            m_player2->setRotation(rot2 * framePos +
                                   m_fields->m_lastP2.m_rotation * (1.f - framePos));
        }

        // updateCamera only writes game-state variables, so loadActualState
        // puts it back.
        updateCamera(dt * 60.0f);
        // GucciBot (2026-12-21): no tick ran, so no level time passed. In a
        // level the hook on it (hook_playlayer.cpp) turns this into the part
        // of the next tick the frame is drawn ahead; an editor playtest, which
        // that hook isn't on, counted the frame's time here on top of its
        // ticks' own, and its saws ran fast. Nothing is drawn ahead there, so
        // since 2026-12-22 it keeps what the last tick drew, as with Frame
        // extrapolation off: with 0 here its faded objects blinked (the hook
        // says why).
        if (pl)
            updateVisibility(0.0f);

        if (m_player1->m_isDart && m_player1->m_waveTrail)
            m_player1->m_waveTrail->setPosition(m_player1->m_position);
        if (m_player2->m_isDart && m_player2->m_waveTrail)
            m_player2->m_waveTrail->setPosition(m_player2->m_position);

        CCLayer::update(dt);
    }

    // GD's update for this update's steps. Off Windows at a rate other than
    // GD's 240, GD takes exactly one tick per update (getModifiedDelta below),
    // so where real time sets the step count -- the editor, Lock delta off --
    // that many ticks are that many updates. On Windows the physStepCount and
    // restorePhysDt midhooks run them inside one update, and at 240 so does
    // getModifiedDelta. A death ends the run of updates, as it ends
    // Calculate's (engine_updater.cpp).
    void gdUpdateSteps(float dt, bool lockDeltaActive) {
#if !GB_NATIVE_ENGINE
        auto& upd = GucciEngine::get()->updater;
        auto* lel = LevelEditorLayer::get();
        int const steps = upd.estimatedStepCount;
        // GD 2.2091's tick loop (core/tick2209.hpp) runs them in one update
        // at any rate, as the Windows midhooks do on 2.2081.
        bool const oneUpdate =
#if GB_GD2091_SITES
            tick2209::live();
#else
            false;
#endif
        // GucciBot (2026-12-22): at 240 too while step backs are kept. The state
        // before a tick is only right between two updates here
        // (keepStepBackState), so each tick gets an update of its own.
        bool const tickByTick = upd.m_tps != 240.0 || (upd.keepsStepBacks() && PlayLayer::get());
        if (!oneUpdate && !lockDeltaActive && tickByTick && steps > 1 && !(lel && lel->m_playbackActive)) {
            for (int i = 0; i < steps; i++) {
                upd.estimatedStepCount = 1;  // what getModifiedDelta gives GD at 240
                upd.keepStepBackState();
                GJBaseGameLayer::update(dt / (float)steps);
#if GB_GD_CHECKPOINT_POLL
                // Between two of these one-tick updates is the exact moment
                // for a checkpoint GD placed in the tick that just ended;
                // left to the next one, the net at the start of its tick took
                // it with GD's clock a tick ahead (hooks/gd_checkpoints.hpp).
                gucci::gdcheckpoints::sync(PlayLayer::get());
#endif
                if (auto* pl = PlayLayer::get(); pl && pl->m_playerDied)
                    break;
                // GucciBot (2026-12-28): an editor playtest ends inside the
                // tick the icon dies in. GD's own loop stops there; one more
                // update went on with player blocks that were gone, and the
                // game closed (a crash log from Android).
                if (lel && lel->m_playbackMode != PlaybackMode::Playing)
                    break;
            }
            return;
        }
#endif
#if GB_GD2091_SITES
        // Whose update this is, for GD's own second one (update, below).
        struct Updating {
            void const* const outer = tick2209::g_updatingLayer;
            explicit Updating(void const* layer) { tick2209::g_updatingLayer = layer; }
            ~Updating() { tick2209::g_updatingLayer = outer; }
        } const updating(this);
#endif
#if !GB_NATIVE_ENGINE
        upd.keepStepBackState();
#endif
        GJBaseGameLayer::update(dt);
    }

    // GucciBot (2026-12-22): a restart the macro itself makes, before the tick
    // it's on: between two ticks, where a restart was when it was recorded.
    // Handed out with that tick's inputs (processReplayAction) it came halfway
    // through one. GD then did the rest of the tick, which moved the new
    // attempt's player a tick nobody counted, and the macro played one tick
    // late from there on. Under the start rules; an older macro plays as it
    // always has. An update that holds several ticks can only take it here on
    // its first: with Lock delta off, that is. Performance mode
    // (runFastLockDelta) and Calculate (stepToward) end theirs before it.
    bool playOwnRestart() {
        auto* gb = GucciEngine::get();
        uint32_t const frame = gb->updater.getFrame() + 1;
        // The Classic search looks its inputs up by another frame.
        if (!gb->isPlaying() || (gb->fwAnalyzing && !gb->analyzerOwnsRun()) || !m_started ||
            PlayLayer::get() != static_cast<GJBaseGameLayer*>(this) || !gb->replay.ownRestartAt(frame))
            return false;
        while (auto action = gb->replay.getNextInput(frame)) {
            if (action->m_type != gb::ActionType::Restart && action->m_type != gb::ActionType::RestartFull)
                continue;
            this->processReplayAction(*action);
            break;
        }
        return true;
    }

    void update(float dt) {
        auto* gb = GucciEngine::get();
        auto& upd = gb->updater;

        if (upd.m_onlyRefresh || !gb->enabled) {
            GJBaseGameLayer::update(dt);
            return;
        }
        if (playOwnRestart())
            return;

#if GB_GD2091_SITES
        // GucciBot (2026-12-22): GD calling its own update a second time, for
        // the ticks a Time Warp trigger left over (core/tick2209.hpp). It's
        // still the update GucciBot started, so it gets that one's count less
        // the ticks that ran, and nothing below is done twice. It used to be
        // taken for a new update: one of Calculate's batches ran its whole
        // count again, and with Lock delta off or in an editor playtest a
        // time of 0 came to no ticks at all, so the ones left over were lost.
        if (dt == 0.0f && tick2209::g_updatingLayer == static_cast<void const*>(this) && tick2209::live()) {
            tick2209::g_botSteps -= std::min(tick2209::g_botSteps, tick2209::g_halfTicksRun / 2);
            tick2209::g_halfTicksRun = 0;
            GJBaseGameLayer::update(dt);
            return;
        }
#endif

        // Lock delta only drives stepping inside a real level, where
        // runSlowLockDelta hands this update exactly one step at a time.
        // Anywhere else -- the editor -- the step count comes from real time,
        // right here.
        bool lockDeltaActive = upd.isLockDelta() && PlayLayer::get();
        if (!lockDeltaActive)
            upd.calculateSteps(dt, (float)upd.getPhysicsDt());

        // Diagnostic: the analyzer's legs are supposed to step exactly as the
        // capture pass did. This prints what the step count actually is per
        // frame while a run is in progress, and whether the post-reset clamp
        // is the thing changing it -- the capture never resets, so it never
        // meets the clamp, while every leg starts with one.
        int const stepsBeforeClamp = upd.estimatedStepCount;

        if (upd.m_respawnTimer > 0) {
            upd.m_respawnTimer--;
            upd.totalStepCount = std::min(upd.totalStepCount, 1);
            upd.estimatedStepCount = std::min(upd.estimatedStepCount, 1);
        }

        if (gb->analyzerOwnsRun() && stepsBeforeClamp != upd.estimatedStepCount)
            gucci::fwEngineLog(fmt::format(
                "[fw][steps] frame={} steps {} -> {} (respawn clamp, {} left)",
                upd.getFrame(), stepsBeforeClamp, upd.estimatedStepCount,
                upd.m_respawnTimer));

#if GB_GD2091_SITES
        // GD 2.2091's tick loop (core/tick2209.hpp): how many ticks GD's
        // update runs this time. Silicate 1.1.2's rule (its update hook, "only
        // batched updates should run the whole step count here") with the
        // 2.2081 midhooks' conditions (physStepCount, engine_updater.cpp): in
        // a level with Accuracy lock delta each update is one tick, as GD's
        // own count made it on 2.2081; Performance, lock delta off,
        // Calculate's batches and the editor run the updater's whole count.
        {
            bool const fastBypass = upd.useFastLockDelta() || !upd.m_lockDelta || upd.m_analysisBatch > 0;
            tick2209::g_botSteps =
                (!fastBypass && PlayLayer::get()) ? 1u : (uint32_t)std::max(upd.estimatedStepCount, 0);
            tick2209::g_halfTicksRun = 0;
        }
#endif

        if (upd.m_extrapolateFrames && upd.getFrame() > upd.m_frameOnLastAttempt) {
            if (shouldExtrapolate()) {
                extrapolateVisualUpdates(dt);
            } else {
                loadActualState();
                gdUpdateSteps(dt, lockDeltaActive);
                storeActualState();
            }
        } else {
            // This used to test the raw lock-delta setting, which is true in
            // the editor too. So in an editor playtest GD's update ran on every
            // drawn frame, including frames where real time said zero steps
            // were due -- and the step-count midhook still produces one step
            // for those. At 360 FPS that is 360 steps a second instead of 240:
            // exactly the 1.5x Nigel measured. Only real-level lock delta may
            // force the call now. The editor's song playback preview runs on
            // GD's own timing, so it keeps the old every-frame behaviour.
            auto* lel = LevelEditorLayer::get();
            bool editorPlayback = lel && lel->m_playbackActive;
            if (lockDeltaActive || upd.estimatedStepCount != 0 || editorPlayback) {
                gdUpdateSteps(dt, lockDeltaActive);
                storeActualState();
            }
        }
        // An update GD ran no tick in: its clicks wait for the next one.
        releaseFromCbf();

        // The legacy TTR recording hook lived here. SLRenderer drives its own
        // capture from CCDirector::drawScene, so this only ever ran against a
        // renderer that could not start. Removed with it in 2.0.

        // Ghosts, ranges and debug overlays are decoration. During a run they
        // are drawn hundreds of times a second over a level that is being
        // restarted constantly, and none of it is being looked at. Analyzer
        // gets the frame budget.
        if (auto* fpl = PlayLayer::get(); fpl && !gb->analyzerOwnsRun()) {
            gbpf::renderAgencyDebug(fpl);
            gbpr::renderPracticeRange(fpl);
            gbju::renderJupiterGhost(fpl);
            gbtr::renderTrainerGhost(fpl);
        }

    }

    // GucciBot (2026-12-22): the kind of start a macro's run was recorded on
    // (core/start_kind.hpp), handed over by PlayLayer::resetLevel's hook. GD
    // takes m_freezeStartCamera for the attempt in here, and clears it at the
    // end of its reset. Set any earlier it would also decide what GD's reset
    // does with the music first, which stays as GD does it for this restart.
    void resetLevelVariables() {
        if (auto const kind = GucciEngine::get()->updater.m_forceStart; kind != startkind::Unknown)
            m_freezeStartCamera = kind == startkind::Held;
        GJBaseGameLayer::resetLevelVariables();
    }

    // The first thing GD's reset calls after filling its random state from the
    // clock, before the objects, the players and the first triggers: the
    // macro's goes in here (seedGdRandom, hook_randtriggergameobject.cpp), by
    // the frame the attempt starts on. The number is turned around (~), so the
    // triggers at the level's very start, which fire inside the reset, don't
    // draw the same values as the first tick's.
    void resetActiveEnterEffects() {
        GJBaseGameLayer::resetActiveEnterEffects();
        if (auto* gb = GucciEngine::get(); gb->updater.m_ruledReset)
            gb->replay.seedGdRandom(~static_cast<uint32_t>(gb->updater.m_frameOnLastAttempt));
    }

    // `offset`: how far into its tick it's pressed, 0 for the edge.
    void addInputToReplay(PlayerButtonCommand cmd, double offset = 0.0) {
        auto* gb = GucciEngine::get();
        if (cmd.m_isPlayer2 && !m_levelSettings->m_twoPlayerMode)
            cmd.m_isPlayer2 = false;
        auto& atom = gb->replay.m_actionAtom;

        uint32_t f = gb->updater.getFrame() + 1;
        if (atom.length() > 0 && atom.m_actions.back().m_frame > f)
            return;
        bool added = atom.addAction(f,
                                    static_cast<gb::ActionType>(cmd.m_button),
                                    cmd.m_isPush,
                                    gb->replay.playerFlipped(cmd.m_isPlayer2),
                                    offset);
        if (gb->isRecording() && added) {
            // Recorded on this game: what Save says the macro was made on.
            gb->replay.stampMadeHere();
            log::info("[GucciBot] Recording: input @ frame {} ({}, btn {}, p{})",
                      f,
                      cmd.m_isPush ? "press" : "release",
                      (int)cmd.m_button,
                      cmd.m_isPlayer2 ? 2 : 1);
        }
    }

    // Silicate's trail buffer snapshots the hitbox either side of the
    // collision pass, so a trail records where the player was pushed to as
    // well as where it moved. Real players only -- never a trajectory fork.
    int checkCollisions(PlayerObject* player, float dt, bool ignoreDamage) {
        bool const real = player && (player == m_player1 || player == m_player2);
        playerbox::fit(player);
        if (real)
            ::Bot::get()->trailBuffer().saveCollision(this, player);
        if (real && legacy::moves(player)) // it has touched everything already
            return 0;

        // Congregation slope diagnostic, see engine_updater.cpp. GD copies
        // m_isOnSlope into m_wasOnSlope at the top of this pass and calls
        // postCollision at the end -- unless the pass returns early.
        bool const p1 = player && player == m_player1 && PlayLayer::get();
        bool const wasOn = p1 && player->m_isOnSlope;
        int const postBefore = gucci::slopediag::g_postCalls;
        if (p1)
            gucci::slopediag::g_checkCalls++;

        // A real player's pass the anticheat spike ended early (GD skips
        // postCollision, and a slope launch with it), while Absense's
        // pathfinder drives - docs/ROUTE_ENGINE_PLAN.md step 1a. Marked by the
        // destroyPlayer hook during this pass, so a death the pathfinder turns
        // into a dead end (which also ends the pass early) does not count.
        auto& absPf = ::Bot::get()->pathfinder();
        bool const watchSpike = real && absPf.isRunning();
        if (watchSpike) absPf.clearSpikeInPass();
        int const result = GJBaseGameLayer::checkCollisions(player, dt, ignoreDamage);
        playerbox::hold(player);
        if (watchSpike && result == 1 && absPf.spikeInPass())
            absPf.noteSpikePass(player == m_player2, GucciEngine::get()->updater.getFrame());

        if (p1 && wasOn && !player->m_isOnSlope) {
            auto* gb = GucciEngine::get();
            gucci::slopediag::log(fmt::format(
                "  {}-CC f={} left slope: ret={} ignoreDamage={} dt={:.4f} postCalled={} "
                "is={} was={} et={:.3f}",
                gb->analyzerOwnsRun() ? "CALC" : "PLAY", gb->updater.getFrame(), result,
                ignoreDamage ? 1 : 0, dt, gucci::slopediag::g_postCalls - postBefore,
                player->m_isOnSlope ? 1 : 0, player->m_wasOnSlope ? 1 : 0,
                player->m_slopeEndTime));
        }

        if (real)
            ::Bot::get()->trailBuffer().saveCollision(this, player);
        return result;
    }

    // Black orb double click (hacks/autoclicker.hpp), recording: whether this
    // click counts twice. Once a tick for each side: what it goes by is the
    // icon as the tick began, and after the first the UFO is on its way up.
    bool countsTwice(PlayerButtonCommand const& cmd) {
        bool& done = m_fields->m_doubled[cmd.m_isPlayer2 ? 1 : 0];
        if (done || !cmd.m_isPush || (int)cmd.m_button != 1 ||
            !Autoclicker::get()->doublesOnBlackOrb(this, cmd.m_isPlayer2))
            return false;
        return done = true;
    }

    // Adds a click to this tick's queue, and right behind it the release and
    // the press that make it two.
    void queueClick(PlayerButtonCommand cmd) {
        bool const twice = countsTwice(cmd);
        m_queuedButtons.push_back(cmd);
        if (!twice)
            return;
        for (bool down : {false, true}) {
            cmd.m_isPush = down;
            m_queuedButtons.push_back(cmd);
        }
    }

    void doubleQueuedClicks() {
        if (!Autoclicker::get()->blackOrbDouble || m_queuedButtons.empty())
            return;
        std::vector<PlayerButtonCommand> const queued(m_queuedButtons.begin(), m_queuedButtons.end());
        m_queuedButtons.clear();
        for (auto const& cmd : queued)
            queueClick(cmd);
    }

    void saveQueuedButtons() {
        for (auto& cmd : m_queuedButtons)
            addInputToReplay(cmd);
    }

    // anticroom's Input FPS. Holds this tick's presses until the next tick on
    // which a frame would start at the configured rate, then lets them through
    // together. If the frame went BACKWARDS the held presses belonged to an
    // attempt that no longer exists, so they are dropped rather than replayed
    // into the new one.
    void holdUntilFrame() {
        auto& upd = GucciEngine::get()->updater;
        auto& held = m_fields->m_heldInputs;
        uint32_t const frame = upd.getFrame();

        if (frame < m_fields->m_heldAt)
            held.clear();
        m_fields->m_heldAt = frame;

        // Element by element: on Android gd::vector and std::vector don't take
        // each other's iterators.
        for (auto const& cmd : m_queuedButtons)
            held.push_back(cmd);
        m_queuedButtons.clear();

        if (!upd.isInputTick(frame))
            return;
        for (auto const& cmd : held)
            m_queuedButtons.push_back(cmd);
        held.clear();
    }

    // anticroom's SCBF. Each live press waits in the recorder until the tick it
    // really arrived in; a press that landed inside that tick is handed to the
    // CBF engine to fire that far into the step, and recorded with the offset.
    // One split point per tick: every press due this tick splits at the first
    // one's offset, as in anticroom's.
    void releaseLiveInputs() {
        auto* gb = GucciEngine::get();
        auto& live = scbf::LiveRecorder::get();
        auto* eng = cbf::Engine::get();
        uint32_t const frame = gb->updater.getFrame();

        live.defer(m_queuedButtons, frame);

        double split = 0.0;
        for (auto const& due : live.takeDue(frame)) {
            if (due.offset <= 0.0) {
                queueClick(due.cmd);
                live.noteAligned(due.cmd);
                continue;
            }

            if (split <= 0.0)
                split = due.offset;
            eng->arm(frame, split);
            auto const place = [&](PlayerButtonCommand const& cmd) {
                if (!eng->capture(frame, static_cast<int>(cmd.m_button), cmd.m_isPush, cmd.m_isPlayer2))
                    return false;
                this->addInputToReplay(cmd, split);
                return true;
            };
            if (!place(due.cmd)) {
                queueClick(due.cmd);
                live.noteAligned(due.cmd);
                continue;
            }
            live.notePlaced(due.cmd);
            if (countsTwice(due.cmd)) {
                auto more = due.cmd;
                for (bool down : {false, true}) {
                    more.m_isPush = down;
                    place(more);
                }
            }
        }
    }

    void processReplayAction(gb::Action& action) {
        auto* gb = GucciEngine::get();
        auto& upd = gb->updater;

        if (action.m_type == gb::ActionType::Death) {
            upd.m_expectsDeath = true;
            gb->replay.m_startingSeedThisAttempt = readGdRandom();
            return;
        }
        if (action.m_type == gb::ActionType::RestartFull) {
            upd.m_expectsDeath = true;
            ((PlayLayer*)this)->fullReset();
            return;
        }
        if (action.m_type == gb::ActionType::Restart) {
            upd.m_expectsDeath = true;
            ((PlayLayer*)this)->resetLevel();
            return;
        }
        if (action.m_type == gb::ActionType::TPS) {
            // GucciBot (2026-12-22): already in: a tick's rate is taken before
            // GD gets its length (GucciUpdater::takeTpsChange). Set here it
            // came one tick late, and ending the frame's ticks with it lost
            // their time. Here it only counts at a reset, which hands over the
            // first tick's actions before any update.
            upd.setTps(action.m_tps);
            return;
        }
        if (action.m_type == gb::ActionType::Player) {
            playerbox::play(this, action.m_player2, action.m_box);
            return;
        }

        int button = (int)action.m_type;
        if (button < 1 || button > 3)
            return;

        // The macro's jump presses count toward the HUD's CPS while it plays
        // (Silicate's spot), before the CBF hand-off below can return with a
        // sub-tick press (review 2026-10-20).
        // By the player the press moves (flagMovesPlayer2), not its stored
        // flag: a 1-player macro recorded with Flip 2-Player Controls on
        // stores every press as player 2's, and player 2's count isn't shown
        // in a 1-player level.
        if (button == 1 && action.m_holding)
            cps::push(gb->replay.flagMovesPlayer2(this, action.m_player2));

        // Tell anticroom's analyzer the moment a press is actually applied,
        // and in what state the player was when it landed -- notably whether
        // the input could be split within the tick or had to be buffered,
        // which is what anticroom's cube CBF investigation hangs on. Inert unless
        // Calculate (the analyzer) is running.
        // Placed exactly where Silicate places it: after the button filter,
        // before the input is handed onward.
        if (auto& acfw = ::Bot::get()->frameWindow(); acfw.running()) {
            // GucciBot (2026-10-23): the player the press moves, as the
            // analyzer's movesPlayer2 takes it (flagMovesPlayer2): in a
            // 2-player level the stored flag outside platformer, Flip 2-Player
            // Controls on or off, and the side it is queued on in a platformer;
            // in a 1-player level player 1.
            auto* actor =
                gb->replay.flagMovesPlayer2(this, action.m_player2) ? m_player2 : m_player1;
            acfw.notePress(action.m_frame,
                           action.m_player2,
                           cbf::canSplit(actor,
                                         SLSettings::get()->frameWindow.cbfTickGround),
                           actor && actor->m_isOnGround,
                           actor ? actor->m_yVelocity : 0.0);
        }

        // Hand the input to the CBF engine. If it is armed for this frame, it
        // holds the input back and fires it between physics sub-steps instead
        // of at the tick boundary -- which is the whole point of a sub-tick
        // window. Returning true means "taken, do not queue it normally".
        //
        // anticroom's gate: only a tick that is actually being split may take
        // the input -- one this input's own sub-tick offset arms (SCBF), or
        // one the analyzer arms. Outside those, stale engine state can't
        // swallow a normal playback input.
        //
        // Keyed by action.m_frame, as the analyzer arms it. Silicate keys by
        // the updater frame; GucciBot looks inputs up one frame ahead
        // (lookupFrame below), so the two differ by one here -- but arm and
        // capture only have to agree with each other, and the split fires on
        // the next physics step either way.
        {
            bool const flipped2 = gb->replay.playerFlipped(action.m_player2);
            auto* eng = cbf::Engine::get();
            double const offset = scbf::offsetOf(action);
            // GucciBot (2026-10-23): Calculate's 2-player fixes split the tick
            // for this input's own player in a 2-player level, so the other
            // player's click on the same tick isn't split with it (anticroom's
            // antics-counter beta.4 changelog; no source). Not for a macro
            // with sub-tick offsets of its own (CBF Recording): its recording
            // split both players on every such tick, so it replays that way.
            // Outside Calculate, and with the switch off: any input, as before.
            int const armFor =
                ::Bot::get()->frameWindow().splitsByPlayer() ? (flipped2 ? 1 : 0) : -1;
            if (offset > 0.0 && !eng->isArmed(action.m_frame, armFor))
                eng->arm(action.m_frame, offset, armFor);
            bool const splits = offset > 0.0 || ::Bot::get()->frameWindow().armsTicks();
            if (splits && eng->capture(action.m_frame, button, action.m_holding, flipped2))
                return;
        }

        // GucciBot's tier sounds were driven from here off its own fwMarks.
        // anticroom's analyzer plays its tier sounds itself, from its render
        // path, so there is nothing to drive from the action dispatch now.

        queueButton(button, action.m_holding, gb->replay.playerFlipped(action.m_player2), 0.0);
    }

    // GucciBot (2026-12-24, issue #34): with Sub-tick clicks on, a click keeps
    // its place in the tick here too. Before, the queue was thrown away and
    // the key was only looked at once a tick, so every input was recorded on
    // the tick's edge. Now the clicks wait in the recorder like any other
    // (releaseLiveInputs): the gravity part runs on the edge with the keys as
    // they were, then the click's part at its place in the tick.
    void performMaintainGravity() {
        auto& live = scbf::LiveRecorder::get();
        // What the tick ends with, by button side: UILayer's own keys.
        std::array<bool, 2> now{m_uiLayer->m_p1Jumping || m_uiLayer->m_p1TouchId != -1,
                                m_uiLayer->m_p2Jumping || m_uiLayer->m_p2TouchId != -1};
        if (!live.splitting()) {
            if (live.recording())
                live.passThrough(m_queuedButtons);  // counts them, on the edge
            m_queuedButtons.clear();
            maintainGravityAt(now[0], now[1], 0.0);
            live.keepKeys(now);
            return;
        }

        uint32_t const frame = GucciEngine::get()->updater.getFrame();
        live.defer(m_queuedButtons, frame);
        std::array<bool, 2> const before = live.keys();
        std::array<bool, 2> inTick = before;
        std::array<bool, 2> clicked{};
        // One split per tick, at the first click's place, as in releaseLiveInputs.
        double split = -1.0;
        for (auto const& due : live.takeDue(frame)) {
            // Only the player's own: the others never counted here.
            if (static_cast<int>(due.cmd.m_button) != 1 || !scbf::isLivePress(due.cmd))
                continue;
            if (split < 0.0)
                split = due.offset;
            inTick[due.cmd.m_isPlayer2] = due.cmd.m_isPush;
            clicked[due.cmd.m_isPlayer2] = true;
            split > 0.0 ? live.notePlaced(due.cmd) : live.noteAligned(due.cmd);
        }
        for (int side = 0; side < 2; ++side) {
            // UILayer has a click already that belongs to a later tick.
            if (live.jumpWaits(side == 1))
                now[side] = inTick[side];
        }
        if (split > 0.0)
            maintainGravityAt(clicked[0] ? before[0] : now[0], clicked[1] ? before[1] : now[1], 0.0);
        maintainGravityAt(now[0], now[1], std::max(split, 0.0));
        live.keepKeys(now);
    }

    // Records and presses what keeps each player on its key, `split` into the
    // tick (0: on its edge). p1J, p2J: the jump keys held, by button side.
    void maintainGravityAt(bool p1J, bool p2J, double split) {
        auto* gb = GucciEngine::get();
        // True: the CBF engine presses it at the split, so the player hasn't
        // changed yet.
        auto const act = [&](bool holding, bool side) {
            auto* eng = cbf::Engine::get();
            uint32_t const frame = gb->updater.getFrame();
            if (split > 0.0)
                eng->arm(frame, split);
            bool const waits = split > 0.0 && eng->capture(frame, 1, holding, side);
            addInputToReplay({.m_button = (PlayerButton)1, .m_isPush = holding, .m_isPlayer2 = side, .m_step = 0},
                             waits ? split : 0.0);
            if (!waits)
                handleButton(holding, 1, !side);
            return waits;
        };

        // UILayer keeps its holds by button side. GucciBot (2026-11-10):
        // swapped only where GD hands a side to the other player (see sideFor:
        // a 2-player level outside platformer), and in a 1-player level both
        // sides are player 1's, as the autoclicker's only-while-holding reads
        // them. Before, Flip 2-Player Controls swapped them everywhere, so in
        // a 1-player level holding Space read as not held and recording made
        // no input at all.
        bool const twoPlayer = m_levelSettings->m_twoPlayerMode;
        if (gb->replay.hasFlippedControls() && twoPlayer && !m_isPlatformer)
            std::swap(p1J, p2J);
        // Each player mirrors what the other was holding before the mirror,
        // both from the same pair. Before (2026-11-10), player 2's line read
        // player 1's already-mirrored hold: with Mirror inverted, player 2
        // never got player 1's mirror (p2 | !(p1 | !p2) is p2), and with
        // neither key down only player 1 was held. Two-player levels only, as
        // the switch says (2026-11-15): in a 1-player level both sides are
        // player 1's, and Mirror inverted held it whatever was pressed.
        if (gb->replay.m_mirrorInputs && twoPlayer) {
            bool const inv = gb->replay.m_mirrorInverted;
            bool const held1 = p1J, held2 = p2J;
            p1J = held1 | (held2 ^ inv);
            p2J = held2 | (held1 ^ inv);
        }
        if (!twoPlayer)
            p1J |= p2J;

        auto* p1 = m_player1;
        if (PlayLayer::get()->m_levelEndAnimationStarted)
            return;

        // The side that moves player 1 (flipped only where GD flips it), for
        // the recording and the press alike: addInputToReplay stores it as
        // playback queues it back. Before, a 2-player platformer with the
        // setting on pressed side 2 here, which moves player 2 there.
        bool const side = gb->replay.sideFor(this, false);
        while (p1->m_isUpsideDown == (p1J == p1->m_jumpBuffered) && !p1->m_controlsDisabled) {
            if (act(p1J ^ p1->m_isUpsideDown, side))
                break;
        }

        // GucciBot (2026-11-10): player 2, in a 2-player level outside
        // platformer, the same way from its own hold (p2J, already swapped by
        // Flip 2-Player Controls and mirrored above) on the side that moves it.
        // Before, the queue was cleared and only player 1 was driven, so
        // player 2's clicks were dropped: it never moved and nothing was
        // recorded for it. Only while the dual is on, where GD moves player 2
        // at all; a click outside it would not change its jump buffer, and
        // the loop would never end. The cap guards against that too: each
        // pass flips the buffer, so two are all a tick should need.
        // 1-player levels and platformer are left as they were.
        //
        // Upright for player 2 is the gravity it had when the dual started
        // (2026-11-10, m_p2DualGravity), not GD's: GD usually starts the dual
        // with player 2 upside down, and judged against GD's upright player 2
        // kept jumping until its key was held. Now, with no key held, it acts
        // as a normal dual player; a gravity change later in the dual is
        // judged against the dual's start.
        auto* p2 = m_player2;
        if (twoPlayer && !m_isPlatformer && p2 && m_gameState.m_isDualMode) {
            bool const side2 = gb->replay.sideFor(this, true);
            bool const startFlipped = gb->practiceFix.m_p2DualGravity == 1;
            auto const flipped2 = [&] { return p2->m_isUpsideDown != startFlipped; };
            for (int pass = 0; pass < 4 && !p2->m_controlsDisabled && flipped2() == (p2J == p2->m_jumpBuffered);
                 ++pass) {
                if (act(p2J ^ flipped2(), side2))
                    break;
            }
        }
    }

    void requeueInverted() {
        auto* gb = GucciEngine::get();
        // A copy of the presses as queued: queueButton below adds the mirrored
        // ones to m_queuedButtons, and adding to a vector while a range-for
        // walks it is undefined (a reallocation leaves the loop reading freed
        // memory) and would walk on into the mirrored presses and mirror them
        // back.
        auto const queued = m_queuedButtons;
        for (auto const& cmd : queued) {
            int key =
                (int)cmd.m_button + ((cmd.m_isPlayer2 && m_levelSettings->m_twoPlayerMode) ? 4 : 0);
            gb::Action a;
            a.m_frame = gb->replay.m_forceNextInput ? std::numeric_limits<uint32_t>::max()
                                                    : gb->updater.getFrame();
            a.m_type = static_cast<gb::ActionType>(cmd.m_button);
            a.m_holding = cmd.m_isPush;
            a.m_player2 = cmd.m_isPlayer2 && m_levelSettings->m_twoPlayerMode;
            gb->replay.m_lastInputs.insert_or_assign(key, a);

            // Two-player levels only, as the switch says (2026-11-15, in-game
            // check): in a 1-player level both sides move player 1, so
            // Mirror inverted followed every press with a release on the same
            // tick and every release with a press, and holds came out
            // inverted in the recording.
            if (!gb->replay.m_mirrorInputs || !m_levelSettings->m_twoPlayerMode)
                continue;
            bool inv = gb->replay.m_mirrorInverted;
            // GucciBot (2026-10-23): onto the other player, which the other
            // side moves whatever Flip 2-Player Controls is set to: the queue
            // holds button sides, and GD hands both to a player the same way.
            // Silicate's playerFlipped(!side) (its GJBaseGameLayer.cpp:437)
            // mirrored onto the same player while the setting was on; with it
            // off the two are the same side.
            queueButton((int)cmd.m_button, cmd.m_isPush ^ inv, !cmd.m_isPlayer2, 0.0);
        }
    }

    // GD's own handleButton, watched for Calculate (GucciBot, 2026-12-22): in
    // the capture pass, did this release end a dash orb's dash? GD ends one in
    // PlayerObject::releaseButton, for each player the click moves, so that
    // player is dashing right before this call and not right after it, on the
    // edge of a tick and in the middle of a split one alike.
    void passButton(bool pressed, int button, bool player1) {
        auto& acfw = ::Bot::get()->frameWindow();
        bool const watch = !pressed && button == 1 && acfw.capturing();
        bool const dash1 = watch && m_player1 && m_player1->m_isDashing;
        bool const dash2 = watch && m_player2 && m_player2->m_isDashing;
        GJBaseGameLayer::handleButton(pressed, button, player1);
        if (watch)
            acfw.noteRelease(!player1, (dash1 && !m_player1->m_isDashing) || (dash2 && !m_player2->m_isDashing));
    }

    void handleButton(bool pressed, int button, bool player1) {
        auto* gb = GucciEngine::get();
        // GucciBot's own button events (editor playtest start, the let-go at a
        // pause during playback) are not the player's: no click sound, no
        // scoring, and never recorded.
        if (gb->suppressInputCapture)
            return GJBaseGameLayer::handleButton(pressed, button, player1);
        // GucciBot (2026-12-22): a press in Mode Off: the key-up a pause left
        // to come for this button (pausehold::LateKeyUps) is this press's now.
        // With the mark left on and Play set in mid-level, that let-go was
        // dropped and the icon stayed held. Here, not from the queue: the Click
        // Between Frames mod takes Mode Off's clicks out of there first.
        if (pressed && gb->isIdle())
            m_fields->m_lateKeyUps.take(!player1, button, true);
        if (button == 1) {
            // GucciBot (2026-10-23): the player the click moves, not its
            // side. Flip 2-Player Controls hands a side to the other player
            // in a 2-player level outside platformer, and in a 1-player level
            // both sides are player 1's. The readers below score or count the
            // click as that player's, and since 2026-10-30 the click sound
            // plays as that player's too (player 2's pack and soft timing).
            bool const mover2 = gb->replay.sideMovesPlayer2(this, !player1);
            triggerClickAudio(mover2, button, pressed);
            if (!gb->isPlaying()) {
                // The Survival Indicator's flash and accuracy (hacks/indicator.hpp).
                if (gb->survivalIndicator)
                    indicator::onRealClick(mover2, pressed);
                if (pressed) {
                    CalibrationService::get().onRealClick();
                    cps::push(mover2);
                }
                // The practice trainers' click bars and Click Indicators
                // scoring: timed off the input event itself, in the frame the
                // click really arrived in, not polled from the menu.
                trainers::onLevelInput(pressed, mover2);
                // Click Indicators' scoring, against the macro it shows.
                clickind::onRealClick(mover2, pressed);
            }
        }
        // GucciBot records a press twice over -- here, and from the queue in
        // processQueuedButtons -- and normally the second copy is swallowed
        // because both land on the same frame. Two cases break that, and in
        // both the queue path has to be the only one:
        //   - Input FPS holds queued presses until the next input tick. A copy
        //     recorded here lands on the raw tick instead, so the macro gets
        //     the press twice on two different frames.
        //   - A press fired by CBF mid-step is the replay's own input being
        //     split into the tick, not a new one (anticroom's guard).
        //   - CBF Recording (SCBF) holds each press until the tick it really
        //     arrived in and records it there with its offset. A copy recorded
        //     here would land on the arrival frame, with no offset.
        // Silicate only records from the queue unless its alternate-hook
        // setting is on, which is why it never had the first problem.
        //   - (2026-10-23) The game working through a queue that was just
        //     recorded. The second copy was only ever swallowed when a tick had
        //     one event: addAction drops an event that repeats the frame's
        //     previous one, and a tick of release, press, release recorded
        //     R P R from the queue and then P R again from here - R P R P R,
        //     a press and a release the game never took. Absense's pathfinder
        //     plays ticks like that all the time (taps from a held button, its
        //     double presses), so its paths came back with phantom presses
        //     that only showed at the next orb: ToE2 paths finished in the
        //     run and died on a cold replay at 10%.
        if (!gb->isRecording() || gb->updater.inputFpsActive() ||
            cbf::Engine::get()->m_midStep || scbf::LiveRecorder::get().recording() || s_queueRecorded) {
            // Black orb double click, with the bot Off: here, where the Click
            // Between Frames mod's clicks come through as well. A recording
            // has the added click in the queue already.
            bool const twice = gb->isIdle() && pressed && button == 1 &&
                               Autoclicker::get()->doublesOnBlackOrb(this, !player1);
            passButton(pressed, button, player1);
            if (twice) {
                passButton(false, button, player1);
                passButton(true, button, player1);
            }
            return;
        }
        addInputToReplay({.m_button = (PlayerButton)button,
                          .m_isPush = pressed,
                          .m_isPlayer2 = !player1,
                          .m_step = 0});
        GJBaseGameLayer::handleButton(pressed, button, player1);
    }

    // Deterministic object variance, ported from Silicate 2026-09-22.
    //
    // GD gives objects driven by move/rotate/scale/advance-follow triggers a
    // per-object "variance index" that randomises their motion. Left alone it
    // is not reproducible, so a macro replays against objects that are not
    // where they were when it was recorded.
    //
    // GucciBot already carried the whole apparatus for fixing this -- the
    // macro header stores an rngSeed, m_startingSeed and
    // m_startingSeedThisAttempt are maintained on reset, and checkpoints save
    // and restore m_varianceValues -- and then never applied any of it to the
    // objects, because this hook was not ported. The seed was being written to
    // every macro file and read back and used for nothing.
    //
    // Derives each object's index from the seed and the object's own immutable
    // properties, so it is stable across attempts and identical for the same
    // macro every time.
    void processMoveActionsStep(float dt, bool visibleFrame) {
        auto* gb = GucciEngine::get();

        auto const hashObject = [&](GameObject* object, int group, int index) {
            return (int)((gb->replay.m_startingSeed *
                          (int)(object->m_objectID + 5541) *
                          (int)(std::fabs(object->m_startPosition.x) + 1.0) *
                          (int)(std::fabs(object->m_startPosition.y) + 1.0) *
                          ((int)object->m_zLayer + 2137) *
                          (object->m_groupCount + 6969) *
                          ((int)object->m_isObjectBlack * 420 + 14) *
                          ((int)(std::fabs(object->m_startRotationX) * 6.7 + 1.0) *
                           (index + 67)) *
                          (group + 2137)) %
                         1777);
        };

        auto const seedGroup = [&](int group) {
            CCArray* objects = this->getGroup(group);
            if (!objects)
                return;
            for (int i = 0; i < (int)objects->count(); i++) {
                if (auto* object = static_cast<GameObject*>(objects->objectAtIndex(i)))
                    object->m_varianceIndex = hashObject(object, group, i);
            }
        };

        for (auto& a : m_gameState.m_advanceFollowInstances)
            seedGroup(a.m_group);
        for (auto& a : m_gameState.m_rotateEffectInstances)
            seedGroup(a.m_targetID);
        for (auto& a : m_gameState.m_scaleEffectInstances)
            seedGroup(a.m_targetID);
        for (auto& a : m_gameState.m_moveEffectInstances)
            seedGroup(a.m_targetID);

        GJBaseGameLayer::processMoveActionsStep(dt, visibleFrame);
    }

    // Click Between Frames, while the bot is Off (DenisGMD's "I clicked ONE
    // button" crash, 2026-12-13). Once per GD update it takes the queued
    // clicks and sorts them into ticks by how long the drawn frame was. Lock
    // delta runs several updates in one drawn frame, and from the second on
    // that length is 0. A click still waiting then was divided by it: the tick
    // got a NaN length, the player a NaN position, and GD died on that
    // ("vector too long", under updateVerifyDamage). Clicks wait like that when
    // the frame's first update runs no tick: GD skips one after a level starts,
    // restarts or unpauses (m_resumeTimer). It also drops a click that has no
    // time stamp, and GucciBot's own have none (the autoclicker's, a hold kept
    // through a respawn).
    //
    // So neither kind goes through it. They leave the queue just before it
    // looks and are back for the same tick, where the game takes them itself;
    // the clicks of a frame's first update still go to it. Reproduced on GD
    // 2.2091 with Click Between Frames 1.5.2 (2026-12-16), in a level that
    // starts as a ship. No use on macOS: there it reads the queue from
    // GJBaseGameLayer::update, before this runs, but it times every update
    // there, so it never divides by 0.
    void holdFromCbf() {
        static Mod* const cbf = Loader::get()->getLoadedMod("syzzi.click_between_frames");
        if (!cbf || static_cast<GJBaseGameLayer*>(PlayLayer::get()) != this)
            return;
        unsigned const frame = CCDirector::get()->getTotalFrames();
        bool const again = m_fields->m_cbfFrame == frame;
        m_fields->m_cbfFrame = frame;
        // Paused, by GucciBot (syncInputMods) or the player: it takes nothing.
        if (m_queuedButtons.empty() || cbf->getSettingValue<bool>("soft-toggle"))
            return;

        std::vector<PlayerButtonCommand> const queued(m_queuedButtons.begin(), m_queuedButtons.end());
        m_queuedButtons.clear();
        for (auto const& cmd : queued) {
            if (again || cmd.m_timestamp == 0.0)
                m_fields->m_heldFromCbf.push_back(cmd);
            else
                m_queuedButtons.push_back(cmd);
        }
    }

    void releaseFromCbf() {
        auto& held = m_fields->m_heldFromCbf;
        if (held.empty())
            return;
        std::vector<PlayerButtonCommand> const since(m_queuedButtons.begin(), m_queuedButtons.end());
        m_queuedButtons.clear();
        for (auto const& cmd : held)
            m_queuedButtons.push_back(cmd);
        for (auto const& cmd : since)
            m_queuedButtons.push_back(cmd);
        held.clear();
    }

    // GucciBot (2026-12-21): a pause ends every hold (hooks/pause_hold.hpp).
    // Recording, GD about to pause: it plays the clicks still waiting for
    // their tick straight through handleButton, which leaves them out of the
    // macro under Input FPS and Sub-tick clicks. They're kept from it for the
    // next tick, Sub-tick clicks' on the tick's edge, where the let-go after
    // them lands.
    void keepWaitingClicks() {
        auto& waiting = m_fields->m_waitingAtPause;
        auto& live = scbf::LiveRecorder::get();
        bool const onEdge = live.splitting();
        if (onEdge)
            for (auto const& due : live.takeDue(std::numeric_limits<uint32_t>::max()))
                waiting.push_back(due.cmd);
        for (auto const& cmd : m_queuedButtons)
            waiting.push_back(cmd);
        m_queuedButtons.clear();
        if (onEdge)
            for (auto& cmd : waiting)
                cmd.m_timestamp = 0.0;
    }

    void putWaitingClicksBack() {
        for (auto const& cmd : m_fields->m_waitingAtPause)
            m_queuedButtons.push_back(cmd);
        m_fields->m_waitingAtPause.clear();
    }

    pausehold::Mirror mirrorMode() {
        auto& rs = GucciEngine::get()->replay;
        if (!rs.m_mirrorInputs || !m_levelSettings->m_twoPlayerMode)
            return pausehold::Mirror::Off;
        return rs.m_mirrorInverted ? pausehold::Mirror::Inverted : pausehold::Mirror::On;
    }

    // The buttons down now, by the side they're queued on: what the macro has
    // pressed, what a player holds, then the clicks Input FPS keeps waiting.
    pausehold::Buttons heldNow() {
        auto& rs = GucciEngine::get()->replay;
        auto held = pausehold::heldByMacro(rs.m_actionAtom.m_actions, rs.m_actionAtom.length(),
                                           m_levelSettings->m_twoPlayerMode, rs.hasFlippedControls());
        for (int button = 1; button <= 3; ++button) {
            if ((bool)m_player1->m_holdingButtons[button])
                held.at(rs.sideFor(this, false), button) = true;
            if (m_gameState.m_isDualMode && (bool)m_player2->m_holdingButtons[button])
                held.at(rs.sideFor(this, true), button) = true;
        }
        if (GucciEngine::get()->updater.inputFpsActive())
            for (auto const& cmd : m_fields->m_heldInputs)
                held.click(cmd.m_isPlayer2, (int)cmd.m_button, cmd.m_isPush, mirrorMode());
        return held;
    }

    // Recording, GD has paused or resumed: a let-go for whatever is still held
    // goes into the queue, after the clicks still waiting there. The next tick
    // takes it like any let-go, so it's in the macro, and the level sees it at
    // the same moment of the tick as in playback.
    void endHolds() {
        auto& rs = GucciEngine::get()->replay;
        auto const mirror = mirrorMode();
        auto held = this->heldNow();
        // The sides with a key down. Mirror inverted also holds a side while
        // none is down there: that hold is the mirror's and goes on.
        pausehold::Buttons keys{m_levelSettings->m_twoPlayerMode};
        for (auto const& [key, last] : rs.m_lastInputs)
            keys.at(key > 4, key > 4 ? key - 4 : key) = last.m_holding;
        if (GucciEngine::get()->updater.inputFpsActive())
            for (auto const& cmd : m_fields->m_heldInputs)
                keys.at(cmd.m_isPlayer2, (int)cmd.m_button) = cmd.m_isPush;
        for (auto const& cmd : m_queuedButtons) {
            held.click(cmd.m_isPlayer2, (int)cmd.m_button, cmd.m_isPush, mirror);
            keys.at(cmd.m_isPlayer2, (int)cmd.m_button) = cmd.m_isPush;
        }
        for (int button = 1; button <= 3; ++button) {
            for (bool side2 : {false, true}) {
                if (!held.at(side2, button) || (mirror == pausehold::Mirror::Inverted && !keys.at(side2, button)))
                    continue;
                queueButton(button, false, side2, 0.0);
                held.click(side2, button, false, mirror);
                m_fields->m_letGoWaits = true;
            }
        }
        m_fields->m_fromPause = m_queuedButtons.size();
        m_fields->m_lateKeyUps.afterPause();
    }

    // Recording, and the level resets before a tick took the pause's let-go
    // (Restart in the pause menu). It belongs to the attempt that ends here:
    // left to the reset, it would be the new one's, a release at frame 1 with
    // no press before it.
    void letGoBeforeReset() {
        m_fields->m_fromPause = 0;
        if (!m_fields->m_letGoWaits)
            return;
        m_fields->m_letGoWaits = false;
        m_fields->m_heldInputs.clear();
        // An intentional death lets go of both players itself, and its macro
        // goes on: let go of here, onReset would add a release after it.
        if (GucciEngine::get()->updater.m_canDie)
            return;
        for (auto* player : {m_player1, m_player2})
            for (int button = 1; button <= 3; ++button)
                if ((bool)player->m_holdingButtons[button])
                    player->releaseButton(static_cast<PlayerButton>(button));
    }

    // Playback, GD has paused or resumed: a button the player holds and the
    // macro doesn't is let go of.
    void endOwnHolds() {
        auto* gb = GucciEngine::get();
        auto& rs = gb->replay;
        // Frame Extrapolation may be drawing the players between two ticks.
        loadActualState();
        auto macros = pausehold::heldByMacro(rs.m_actionAtom.m_actions, rs.m_inputIndex,
                                             m_levelSettings->m_twoPlayerMode, rs.hasFlippedControls());
        auto letGo = [&](PlayerObject* player, bool side2) {
            for (int button = 1; button <= 3; ++button)
                if ((bool)player->m_holdingButtons[button] && !macros.at(side2, button))
                    GJBaseGameLayer::handleButton(false, button, !side2);
        };
        gb->suppressInputCapture = true;
        letGo(m_player1, rs.sideFor(this, false));
        if (m_gameState.m_isDualMode)
            letGo(m_player2, rs.sideFor(this, true));
        gb->suppressInputCapture = false;
        m_fields->m_lateKeyUps.afterPause();
    }

    // A key held through a pause (or the Space that pressed Resume) comes up
    // after its button was let go of. In plain GD that does nothing. Recorded,
    // it would be a release with no press before it; in playback, it would let
    // go of the macro's hold. The first `fromPause` events came before it.
    void dropLateKeyUps(size_t fromPause) {
        // GucciBot (2026-12-22): nearly no tick has one, and only then is
        // heldNow asked, which goes through the whole macro. Asked on every
        // tick with a click, it made recording slower the longer the macro got.
        if (!m_fields->m_lateKeyUps.anyIn(m_queuedButtons, fromPause))
            return;
        bool const playing = GucciEngine::get()->isPlaying();
        auto held = this->heldNow();
        std::vector<PlayerButtonCommand> const queued(m_queuedButtons.begin(), m_queuedButtons.end());
        m_queuedButtons.clear();
        for (size_t i = 0; i < queued.size(); ++i) {
            auto const& cmd = queued[i];
            int const button = (int)cmd.m_button;
            if (i >= fromPause && m_fields->m_lateKeyUps.take(cmd.m_isPlayer2, button, cmd.m_isPush) &&
                (playing || !held.at(cmd.m_isPlayer2, button)))
                continue;
            held.click(cmd.m_isPlayer2, button, cmd.m_isPush, mirrorMode());
            m_queuedButtons.push_back(cmd);
        }
    }

    void processQueuedButtons(float dt, bool clearInputQueue) {
        size_t const fromPause = std::exchange(m_fields->m_fromPause, 0);
        bool const letGoWaits = std::exchange(m_fields->m_letGoWaits, false);
        releaseFromCbf();
        auto* gb = GucciEngine::get();
        // Maintain gravity's player-2 upright (GucciPracticeFix::m_p2DualGravity):
        // the gravity player 2 has on the first tick of the dual, kept until
        // the dual ends. Only read in a 2-player level outside platformer. Kept
        // with the bot off too (2026-11-10), so a dual that ends while it's off
        // doesn't leave the old upright for the next one.
        {
            auto& ref = gb->practiceFix.m_p2DualGravity;
            if (!m_levelSettings->m_twoPlayerMode || m_isPlatformer || !m_player2 || !m_gameState.m_isDualMode)
                ref = -1;
            else if (ref < 0)
                ref = m_player2->m_isUpsideDown ? 1 : 0;
        }
        // Off Windows, once: GD's press stamps against SCBF's clock (log only).
        scbf::noteClock(m_queuedButtons);
        if (!gb->enabled)
            return GJBaseGameLayer::processQueuedButtons(dt, clearInputQueue);

        playerbox::startTick(this);
        gb->practiceFix.updatePlatformerInputs(m_queuedButtons);
        // Absense's pathfinder in realtime: this tick's planned input. A no-op
        // unless it is driving the game.
        ::Bot::get()->pathfinder().liveInput();

        // anticroom: an input the CBF engine took but never got to split --
        // the tick it was armed for didn't run the split -- would otherwise
        // never fire at all. Fire it on the tick edge instead.
        if (auto* eng = cbf::Engine::get(); eng->hasPending())
            eng->flushOrphaned();

        if (gb->replay.m_ignoreInputs && gb->isPlaying())
            m_queuedButtons.clear();
        else if (gb->isPlaying())
            dropLateKeyUps(0);

        if (gb->isRecording()) {
            if (gb->replay.m_maintainGravity) {
                performMaintainGravity();
                return;
            }
            dropLateKeyUps(fromPause);
            m_fields->m_doubled = {};
            auto& live = scbf::LiveRecorder::get();
            if (gb->updater.inputFpsActive())
                holdUntilFrame();
            else if (live.splitting())
                releaseLiveInputs();
            else if (live.recording())
                live.passThrough(m_queuedButtons);
            if (!live.splitting())
                doubleQueuedClicks();
            requeueInverted();
            saveQueuedButtons();
            // The game's own processQueuedButtons below hands these to
            // handleButton, which must not record them a second time.
            struct QueueRecorded {
                QueueRecorded() { s_queueRecorded = true; }
                ~QueueRecorded() { s_queueRecorded = false; }
            } queueRecorded;
            GJBaseGameLayer::processQueuedButtons(dt, clearInputQueue);
            // A pause's let-go is taken now, unless Input FPS still keeps it.
            m_fields->m_letGoWaits = letGoWaits && !m_fields->m_heldInputs.empty();
            return;
        } else if (gb->isPlaying()) {
            uint32_t frame = gb->updater.getFrame();
            // The unshifted branch exists for GucciBot's own analyzer (Juice's
            // design, commit 77b0dad): store the true frame everywhere and
            // compensate only where normal playback applies a queued input.
            //
            // anticroom's analyzer is not that analyzer. It replays GucciBot
            // macros through the ordinary update path, so it needs the same
            // compensation ordinary playback needs. Without it the capture
            // pass -- a plain replay from frame 0, no restores involved --
            // died at frame 193 on a macro that plays fine normally, while
            // with it the same pass reached 3943. Capture and legs were both
            // unshifted, so they agreed with each other and desyncs looked
            // low, but both were running a macro that was not the real one.
            // That is the "counts everything, numbers aren't right" symptom.
            //
            // Pathfinder keeps the unshifted branch: it is GucciBot-native and
            // was built against it.
            bool const acRun = gb->analyzerOwnsRun();
            uint32_t lookupFrame = (gb->fwAnalyzing && !acRun) ? frame : frame + 1;
            // GucciBot (2026-11-10): Calculate's Ship Steering. While a steer
            // leg steers, the measured player's gated inputs are held back
            // (never reach processReplayAction: no CBF, no CPS, no queue), and
            // the controller's tap for this tick goes to GD's queue below, as
            // processReplayAction would queue it. Nothing records it.
            auto& acfw = ::Bot::get()->frameWindow();
            bool const steering = acRun && acfw.steering();
            int const tapFlag = steering ? acfw.steerTapFlag() : -1;
            bool recordedSameTick = false;
            while (auto input = gb->replay.getNextInput(lookupFrame)) {
                if (steering && acfw.steerSwallows(gb->replay.lastHandedIndex()))
                    continue;
                if (tapFlag >= 0 && input->m_type == gb::ActionType::Jump &&
                    gb->replay.playerFlipped(input->m_player2) == gb->replay.playerFlipped(tapFlag != 0))
                    recordedSameTick = true;
                // Nigel's real test (2026-09-06): a Pathfinder result "calculated
                // correctly" but every one of its inputs failed to fire on normal
                // playback (fwAnalyzing == false) -- died at the exact same frame
                // as with no macro at all. [CAP-IN] only ever covered the
                // fwAnalyzing branch, so normal playback had zero visibility into
                // whether getNextInput was even matching anything. Logging both
                // branches (tagged separately) until this is actually diagnosed
                // with real data instead of another guess.
                //
                // In the slope log, with the tick diagnostics on (Updater's
                // m_logFrameIncrements, saved as debug_tick_logs): one line
                // per input went into Geode's log on every playback and every
                // Calculate test.
                if (gb->updater.m_logFrameIncrements)
                    gucci::slopediag::log(fmt::format("[{}] f={} lookupFrame={} inputFrame={} idx={}/{} hold={} p2={}",
                                                      gb->fwAnalyzing ? "CAP-IN" : "PLAY-IN",
                                                      frame,
                                                      lookupFrame,
                                                      input->m_frame,
                                                      gb->replay.m_inputIndex,
                                                      gb->replay.m_actionAtom.m_actions.size(),
                                                      input->m_holding ? 1 : 0,
                                                      input->m_player2 ? 1 : 0));
                processReplayAction(input.value());
            }
            if (steering)
                if (auto const tap = acfw.takeSteerTap(recordedSameTick))
                    queueButton(1, *tap, gb->replay.playerFlipped(tapFlag != 0), 0.0);
        }

        GJBaseGameLayer::processQueuedButtons(dt, clearInputQueue);
    }

    void updateCamera(float dt) {
        auto& upd = GucciEngine::get()->updater;
        upd.m_lastCameraPos = upd.m_currentCameraPos;
        GJBaseGameLayer::updateCamera(dt);

        // Holds the camera on the click being measured instead of letting it
        // fly around as the analyzer restarts the level hundreds of times.
        // This is what the "Lock Camera" setting does -- without it that
        // setting saved, loaded and changed nothing at all.
        if (auto& acfw = ::Bot::get()->frameWindow();
            acfw.cameraLocked() && m_objectLayer) {
            auto const win = cocos2d::CCDirector::sharedDirector()->getWinSize();
            auto const target = acfw.cameraPoint();
            float const sc = m_objectLayer->getScale();
            m_objectLayer->setPosition(
                {win.width / 2.f - target.x * sc, m_objectLayer->getPositionY()});
        }

        upd.m_currentCameraPos = m_objectLayer->getPosition();
    }

    double getModifiedDelta(float dt) {
        auto* gb = GucciEngine::get();
#if GB_GD2091_SITES
        // GD 2.2091's tick loop (core/tick2209.hpp): GD's update takes its
        // step count from tick2209::g_stepCount on every update while the
        // patch is in, so each way out of here sets it to go with the delta
        // it returns. GD's own delta goes with GD's own count.
        if (!gb->enabled) {
            double const d = GJBaseGameLayer::getModifiedDelta(dt);
            tick2209::g_stepCount = tick2209::gdSteps(d, m_gameState.m_timeWarp);
            return d;
        }
#else
        if (!gb->enabled)
            return GJBaseGameLayer::getModifiedDelta(dt);
#endif

        float modDelta = GJBaseGameLayer::getModifiedDelta(dt);

        if (auto* lel = LevelEditorLayer::get(); lel && lel->m_playbackActive) {
#if GB_GD2091_SITES
            tick2209::g_stepCount = tick2209::gdSteps(modDelta, m_gameState.m_timeWarp);
#endif
            return modDelta;
        }

        auto& upd = gb->updater;
        if (upd.m_onlyRefresh) {
#if GB_GD2091_SITES
            tick2209::g_stepCount = 0;  // with a delta of 0, GD runs no step (0x340834)
#endif
            return 0.0f;
        }

        // Click Between Frames takes its clicks as soon as this returns.
        holdFromCbf();

        float tw = m_gameState.m_timeWarp;
        if (tw <= 0.0f)
            tw = 1.0f;
#if GB_GD2091_SITES
        // The bot's count, each tick exactly one tick long: the same one-tick
        // delta GucciBot hands GD everywhere else (below), times the count,
        // so GD's per-tick values (the total over the count) come out as one
        // tick's, exactly (a float times a small integer is exact in a
        // double). Silicate 1.1.2's getModifiedDelta, which multiplies by its
        // m_physicsStepCount the same way.
        if (tick2209::live()) {
            uint32_t const n = tick2209::g_botSteps;
            tick2209::g_stepCount = n;
            double const oneTick = (float)upd.getPhysicsDt() * std::fmin(tw, 1.0f);
            return oneTick * n;
        }
#endif
#if !GB_NATIVE_ENGINE
        // What the physStepCount and restorePhysDt midhooks do on Windows
        // (engine_updater.cpp), under the same condition: GD runs the step
        // count the updater worked out in this one update. GD's update runs
        // max(1, round(delta * 240 / min(timeWarp, 1))) steps (read from the
        // Windows binary, 0x237a5b-0x237a99), so at GD's own 240 TPS that many
        // ticks' worth is exactly that many ticks of exactly one tick each.
        // Without it every update was one tick off Windows, and Calculate's
        // batched steps (m_analysisBatch), the Performance lock delta and
        // runs without lock delta all advanced one tick where they asked for
        // several. At any other rate GD would cut the steps differently, so
        // there it stays one tick per update (runUpdates steps Calculate's
        // batches one tick at a time instead).
        if (upd.m_tps == 240.0) {
            bool const fastBypass = upd.useFastLockDelta() || !upd.m_lockDelta || upd.m_analysisBatch > 0;
            if (fastBypass || !PlayLayer::get()) {
                double const oneTick = (float)upd.getPhysicsDt() * std::fmin(tw, 1.0f);
                return oneTick * std::max(1, upd.estimatedStepCount);
            }
        }
#endif
        return (float)upd.getPhysicsDt() * std::fmin(tw, 1.0f);
    }

    void gameEventTriggered(GJGameEvent event, int p1, int p2) {
        // A copy of the player in Absense's look-ahead landing or jumping runs
        // the game's own code, which reports the event to the level -- its
        // event triggers would spawn real groups. The run fires its own event
        // listeners instead (world::onEvent). This slot held `if (false)`
        // until the look-ahead it is about existed here (2026-09-28).
        auto& t = ::Bot::get()->trajectory();
        if (t.drawing() || t.simulating()) {
            world::onEvent((int)event, p1, p2);
            return;
        }
        // GucciBot (2026-10-23): a copy's event outside a simulated tick is no
        // more the level's than one inside it. The copies are set up from the
        // real player between ticks (Sim::begin, a restore), and putting back
        // a copy's gravity that an earlier run left flipped raises
        // GravityRestored: that went to the real game - the level's event
        // triggers could fire on it, the real effect manager stamped it, and
        // the World took that stamp into the next run's state. The second of
        // two runs from one tick (its copy already the right way up) then
        // began from other stamps than the first, the World's start-up check
        // failed, and the World stayed off for the whole launch - one launch
        // stalled Deadlocked at 23% where every other passed it in a minute.
        if (auto* traj = t.unsafeInner(); traj && p2 != 0 &&
            ((traj->m_fakePlayer1 && p2 == traj->m_fakePlayer1->m_uniqueID) ||
             (traj->m_fakePlayer2 && p2 == traj->m_fakePlayer2->m_uniqueID))) {
            if (world::g_eventTrace)
                world::g_eventTrace->push_back(fmt::format("{}/{}/p{} of a copy, kept from the real game", (int)event, p1, p2));
            return;
        }
        if (world::g_eventTrace) world::g_eventTrace->push_back(fmt::format("{}/{}/p{} to the real game", (int)event, p1, p2));
        if (event == GJGameEvent::CheckpointRespawn &&
            !GucciEngine::get()->practiceFix.m_shouldLoadPlatformer)
            return;
        GJBaseGameLayer::gameEventTriggered(event, p1, p2);
    }

    void destroyObject(GameObject* obj) {
        auto* gb = GucciEngine::get();
        // A copy in Absense's look-ahead broke the block: it is only hidden
        // from the copies and put back when the run is undone, never
        // destroyed in the real level or filed as a practice break. (Was
        // `if (false)` until that look-ahead existed here.)
        if (auto& t = ::Bot::get()->trajectory(); t.drawing())
            return;
        else if (t.simulating()) {
            t.simBreak(obj);
            return;
        }
        if (m_isPracticeMode)
            gb->practiceFix.registerBrokenObject(obj);
        GJBaseGameLayer::destroyObject(obj);
    }

    void toggleFlipped(bool flipped, bool noEffects) {
        auto* gb = GucciEngine::get();
        // "Only Recording" was saved and loaded but never read, so No Mirror
        // applied during playback and renders too (queued since 1.7.2).
        if (gb->noMirrorEffect && (!gb->noMirrorRecordingOnly || gb->isRecording())) {
            m_gameState.m_unkBool10 = flipped;
            return;
        }
        GJBaseGameLayer::toggleFlipped(flipped, noEffects);
    }

    void createBackground(int bg) {
        if (GucciEngine::get()->inLayoutLevel())
            bg = 13;
        GJBaseGameLayer::createBackground(bg);
    }
    void createMiddleground(int mg) {
        if (GucciEngine::get()->inLayoutLevel()) {
            if (m_middleground) {
                m_middleground->removeFromParent();
                m_middleground = nullptr;
            }
            return;
        }
        GJBaseGameLayer::createMiddleground(mg);
    }
    void createGroundLayer(int g, int lt) {
        if (GucciEngine::get()->inLayoutLevel()) {
            // GucciBot (2026-12-22): the ground that's there stays. As the last
            // step of a reset GD makes a new ground if the one there isn't the
            // level's (syncBGTextures), and a layout's never is. The new one
            // isn't in place until the next tick: its ceiling covered the
            // screen, so a respawn or restart held on its first frame was
            // black. (GD's createBackground checks for this by itself.)
            if (m_groundLayer && m_groundLayer->getTag() == 18)
                return;
            g = 18;
            lt = 2;
        }
        GJBaseGameLayer::createGroundLayer(g, lt);
    }
    void updateColor(cocos2d::ccColor3B& col,
                     float ft,
                     int cid,
                     bool bl,
                     float op,
                     cocos2d::ccHSVValue& hsv,
                     int cid2,
                     bool co,
                     EffectGameObject* eo,
                     int u1,
                     int u2) {
        if (GucciEngine::get()->inLayoutLevel())
            return;
        GJBaseGameLayer::updateColor(col, ft, cid, bl, op, hsv, cid2, co, eo, u1, u2);
    }
    void triggerGradientCommand(GradientTriggerObject* obj) {
        if (GucciEngine::get()->inLayoutLevel())
            return;
        GJBaseGameLayer::triggerGradientCommand(obj);
    }
    // Layout mode: area fade and area tint triggers don't touch what's left
    // (GucciBot, 2026-12-21; Silicate leaves them, and a faded spike still
    // kills). Area move, rotate and scale change what you can touch, so they
    // run. GD calls this for fade and tint only as it draws a frame.
    void processAreaEffects(gd::vector<EnterEffectInstance>* effects,
                            GJAreaActionType type,
                            float dt,
                            bool visibleFrame) {
        if ((type == GJAreaActionType::Fade || type == GJAreaActionType::Tint) &&
            GucciEngine::get()->inLayoutLevel())
            return;
        GJBaseGameLayer::processAreaEffects(effects, type, dt, visibleFrame);
    }
    // Layout mode: the particles a Spawn Particle trigger (3608) fires, and the
    // ones a level gives its pickups, don't draw (GucciBot, 2026-12-22). The
    // particle object is decoration and hidden, but GD never looks at that here,
    // and a burst can cover a block or your icon. All this does is draw. The
    // other overload, which the trigger comes in through, runs as before: it
    // picks the burst's place with GD's random numbers, and random spawn delays
    // come from the same ones.
    void spawnParticleTrigger(int particleID, cocos2d::CCPoint position, float rotation, float scale) {
        if (GucciEngine::get()->inLayoutLevel())
            return;
        GJBaseGameLayer::spawnParticleTrigger(particleID, position, rotation, scale);
    }
};

// GD's pause and its resume (hooks/pause_hold.hpp, from hook_playlayer.cpp).
namespace gucci::pausehold {

    // GucciBot lets go itself only while the player records. Maintain gravity
    // sets the button from UILayer's keys on every tick, so GD forgetting them
    // is its let-go; and a pathfinder's plan goes on after a pause with the
    // button it held.
    static bool playerRecords() {
        auto* gb = GucciEngine::get();
        return gb->enabled && gb->isRecording() && !gb->replay.m_maintainGravity &&
               !::Bot::get()->pathfinder().drivesGame();
    }

    void beforePause(GJBaseGameLayer* layer) {
        auto* gb = GucciEngine::get();
        if (playerRecords())
            static_cast<GB7GJBaseGameLayer*>(layer)->keepWaitingClicks();
        else if (gb->enabled && gb->isPlaying() && gb->replay.m_ignoreInputs)
            layer->m_queuedButtons.clear();  // as every tick does
    }

    void afterPause(GJBaseGameLayer* layer, bool paused) {
        auto* gb = GucciEngine::get();
        static_cast<GB7GJBaseGameLayer*>(layer)->putWaitingClicksBack();
        if (!paused)
            return;
        // GD forgot the walking keys too: a respawn doesn't press them again.
        auto& pf = gb->practiceFix;
        pf.m_p1Left = pf.m_p1Right = pf.m_p2Left = pf.m_p2Right = false;
        if (playerRecords())
            static_cast<GB7GJBaseGameLayer*>(layer)->endHolds();
        // Not a run of Calculate or the Classic Pathfinder (fwAnalyzing): what
        // those hold is their own.
        // GucciBot (2026-12-22): with Block inputs during playback on too. A
        // hold from before Play was set (in the pause menu of a recording) was
        // kept until the next restart: its key-up is blocked, and so is the
        // let-go the recording had waiting.
        else if (gb->enabled && gb->isPlaying() && !gb->fwAnalyzing)
            static_cast<GB7GJBaseGameLayer*>(layer)->endOwnHolds();
    }

    void beforeReset(GJBaseGameLayer* layer) {
        static_cast<GB7GJBaseGameLayer*>(layer)->letGoBeforeReset();
    }

} // namespace gucci::pausehold

// ENGINE_AUDIT §1.5: Silicate's GJEffectManager hook. Layout Mode hid
// decoration and colours through the GJBaseGameLayer hooks above, but pulse
// and opacity triggers kept running, so objects still flashed and faded.
class $modify(GB7GJEffectManager, GJEffectManager) {
    void updateEffects(float dt) {
        if (GucciEngine::get()->inLayoutLevel()) {
            m_pulseEffectMap.clear();
            m_pulseEffectVector.clear();
            m_opacityEffectMap.clear();

            // GucciBot (2026-12-21): the layout's blue, GD's own default
            // background and ground (Nigel's pick, 2026-11-23). With
            // updateColor blocked above, not even the level's start colors
            // load and every channel is GD's untouched white: the "gray"
            // layout. The blue was written by the path preview alone, so it
            // showed only with Show Trajectory on. Here it holds from the first
            // frame, through restarts and respawns too: GD turns a channel into
            // what it draws in this function, as a level or a checkpoint loads
            // and on every tick.
            cocos2d::ccColor3B const background{40, 125, 255}, ground{0, 102, 255};
            for (int const id : {1000, 1001, 1009, 1013, 1014}) {  // background, ground 1 and 2, middleground 1 and 2
                if (auto* action = getColorAction(id)) {
                    action->m_color = id == 1001 || id == 1009 ? ground : background;
                    // A color trigger's fade can't pull it away (step() ends on
                    // m_toColor), nor can a copied color.
                    action->m_fromColor = action->m_toColor = action->m_color;
                    action->m_copyID = 0;
                }
            }
        }
        GJEffectManager::updateEffects(dt);
    }
};

// Layout mode: the level's shaders (pixelate, blur, invert and the rest) don't
// draw over a layout. Silicate's ShaderLayer hook (by peony, GPL-3), ported
// 2026-12-21. GD works out the shaders of each frame here and then, with this
// flag off, draws the level without the shader layer
// (GJBaseGameLayer::updateShaderLayer).
class $modify(GB7ShaderLayer, ShaderLayer) {
    void performCalculations() {
        if (GucciEngine::get()->inLayoutLevel()) {
            m_state.m_usesShaders = false;
            return;
        }
        ShaderLayer::performCalculations();
    }
};

#if GB_NATIVE_ENGINE // Windows midhooks and raw addresses (core/platform.hpp)
$execute {
    util_midhook(geode::base::get() + 0x23E173, "shakeRandom1", shakeRandomOverride);
    util_midhook(geode::base::get() + 0x23E1A1, "shakeRandom2", shakeRandomOverride);
    util_midhook(geode::base::get() + 0x23E1CB, "shakeRandom3", shakeRandomOverride);
    util_midhook(geode::base::get() + 0x23E1E9, "shakeRandom4", shakeRandomOverride);
    util_midhook(geode::base::get() + 0x20FEDC, "teleportRandomOverride", teleportRandomOverride);
    util_midhook(geode::base::get() + 0x3A3657, "checkpointPlacement", overrideCheckpointPlacement);
}
#endif

#if GB_GD2091_SITES
// GD 2.2091 (Geode 6): the shake and teleport midhooks at Silicate 1.1.2's
// addresses, each placed only if GD's code there is what Silicate found
// (core/gd_addresses.hpp). The checkpoint placement midhook isn't placed: the
// GD function it sits in, tryPlaceCheckpoint, is replaced by GucciBot's own
// on every platform (hook_playerobject.cpp), so its code never runs. While
// the teleport midhook is in, the off-Windows stand-in steps aside
// (portable_teleport.cpp). Untested in a 2.2091 game.
$execute {
    using namespace gucci::gdaddr::v2091;
    for (auto const* s : {&kShake1, &kShake2, &kShake3, &kShake4})
        util_guarded_midhook(geode::base::get() + s->offset, s->expect, s->name, shakeRandomOverride);
    util_guarded_midhook(geode::base::get() + kTeleportRandom.offset, kTeleportRandom.expect,
                         kTeleportRandom.name, teleportRandomOverride);
}
#endif
