#include <Geode/modify/GJBaseGameLayer.hpp>
#include "core/geode_compat.hpp" // gucci::stdPath
#include "core/GucciBot.hpp"
#include "hacks/autoclicker.hpp"
#include "hacks/safemode.hpp"
#include "analysis/trajectory.hpp"
#include "analysis/pathfinder.hpp"
#include "analysis/ac/framewindow.hpp"
#include "core/bot_switch.hpp"
#include "core/mcp_only.hpp"
#include "core/runaway.hpp"
#include "hooks/gd_checkpoints.hpp"
#include "hooks/util_midhook.hpp"
#include "core/gd_addresses.hpp"
#include "core/tick2209.hpp"
#include "render/renderer.hpp"
#include "visual/meter.hpp"
#include "trailbuf/trailbuf.hpp"
#include "analysis/ac/shim.hpp"
#include "mcp/mcp_server.hpp"
#include "mcp/tickprobe.hpp"
#include "replay/scbf_input.hpp"
#include "replay/subtick_preview.hpp"
#include "absense/compat/bot.hpp"
#include "absense/pathfinder/pathfinder.hpp"
#include "absense/trajectory/trajectory.hpp"
#include "absense/world/world.hpp"
#include "absense/glue.hpp"
#include "absense/judge.hpp"
#include "ai/job.hpp"
#include "legacy/game.hpp"
#include "tools/queue.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <Geode/modify/CCActionManager.hpp>
#if GB_GD2091_SITES
#include <Geode/modify/PlayLayer.hpp> // GBTickEnd2091
#endif
#if GB_NATIVE_ENGINE
#include <safetyhook.hpp>
#endif
#if GB_IMGUI_FROM_DRAWSCENE
#include <imgui-cocos.hpp>
#endif
#include <fstream>
#include <chrono>
#include <climits>
#include <cmath>

using namespace geode::prelude;

using namespace gucci;

static std::ofstream g_slopeLog;
// At most 50 MB a launch, as the frame-window and Assistant Access logs:
// during playback and rendering every tick writes a line, and one 2-hour
// launch grew it to 18.8 MB (2026-11-18). Past the cap a last line says so
// and nothing more is written until the next launch starts the file over.
static constexpr uint64_t kSlopeLogCap = 50ull * 1024 * 1024;
static uint64_t g_slopeLogBytes = 0;
static bool g_slopeLogCapped = false;
static void slopeLog(const std::string& line) {
    if (g_slopeLogCapped)
        return;
    if (!g_slopeLog.is_open()) {
        auto path = gucci::stdPath(Mod::get()->getSaveDir()) / "guccibot_slope.log";
        g_slopeLog.open(path, std::ios::out | std::ios::trunc);
        log::info("[SLOPE] log file at: {}", path.string());
    }
    // The file only: during playback and rendering this runs every tick,
    // and copying each line into Geode's log flooded it.
    if (g_slopeLog.is_open()) {
        if (g_slopeLogBytes + line.size() + 1 > kSlopeLogCap) {
            g_slopeLog << "--- 50 MB reached: nothing more is written this launch ---\n";
            g_slopeLog.flush();
            g_slopeLogCapped = true;
            log::info("[SLOPE] log reached 50 MB; it stops here until the next launch");
            return;
        }
        g_slopeLog << line << '\n';
        g_slopeLogBytes += line.size() + 1;
        g_slopeLog.flush();
    }
}

// Congregation slope diagnostic. Under the analyzer's capture GD's
// leave-the-slope block in PlayerObject::postCollision has never run -- not
// once in 42,460 frames -- while every normal run hits it at frame 168. The
// hooks count GD's collision passes on the real player 1 per tick and log
// what postCollision sees whenever the slope flags differ; the per-frame line
// below prints the counts.
namespace gucci::slopediag {
    int g_checkCalls = 0;
    int g_postCalls = 0;
    void log(std::string const& line) {
        slopeLog(line);
    }
}

static std::ofstream g_frameIncLog;
void gucci::logFrameIncrement(const char* callSite, uint32_t frame, PlayerObject* p) {
    if (!g_frameIncLog.is_open()) {
        auto path = gucci::stdPath(Mod::get()->getSaveDir()) / "guccibot_frameinc.log";
        g_frameIncLog.open(path, std::ios::out | std::ios::trunc);
        log::info("[FRAMEINC] log file at: {}", path.string());
    }
    if (g_frameIncLog.is_open()) {
        g_frameIncLog << callSite << " -> frame " << frame;
        if (p) {
            g_frameIncLog << " pos=(" << p->m_position.x << "," << p->m_position.y << ")"
                          << " vel=(" << p->m_playerSpeed << "," << p->m_yVelocity << ")"
                          << " grnd=" << (p->m_isOnGround ? 1 : 0);
        }
        g_frameIncLog << '\n';
        g_frameIncLog.flush();
    }
}

float GucciUpdater::getTimeWarp() const {
    // GucciBot (2026-12-22): an editor playtest's too. It read 1 there, so with
    // a slow-motion trigger a playtest got its ticks counted at full length and
    // run at the slow one: at half speed it went at a quarter.
    GJBaseGameLayer const* layer = PlayLayer::get();
    if (!layer)
        layer = LevelEditorLayer::get();
    if (!layer)
        return 1.0f;
    float const tw = layer->m_gameState.m_timeWarp;
    return tw > 0.0f ? tw : 1.0f;
}

uint32_t GucciUpdater::getFrame() const {
    if (PlayLayer::get())
        return m_frame + static_cast<uint32_t>(m_frameOnLastAttempt);
    if (auto* lel = LevelEditorLayer::get())
        // Halved to match Silicate's own editor convention (src/bot/updater.cpp,
        // "m_currentProgress / 2 - 1"). This line came over in the original
        // port without the halving, putting editor frames out of step with
        // Silicate's and with how in-level frames count.
        return static_cast<uint32_t>(
            std::max(0, (int)(lel->m_gameState.m_currentProgress / 2) - 1));
    return 0;
}

uint32_t GucciUpdater::getRunningTick() const {
    auto* pl = PlayLayer::get();
    return pl ? m_runningTick.number(pl->m_gameState.m_totalTime, getFrame()) : getFrame();
}

#if !GB_NATIVE_ENGINE
// GucciBot (2026-12-22): on while runSlowLockDelta runs a drawn frame's ticks:
// its updates stay one tick each, also when the macro goes back to 240 TPS on
// the way. Performance took over there, and each of those updates ran the whole
// frame's count.
static bool s_oneTickEach = false;
#endif

bool GucciUpdater::useFastLockDelta() const {
    // Was "return false" -- a stub, not a decision. Restored from Silicate
    // 2026-09-21 while tracing why a slope launch never fires during the
    // analyzer's capture: with this false, GD is fed exactly one physics step
    // per update and never runs its own sub-step loop, which is where its
    // slope state machine lives.
    auto* gb = GucciEngine::get();
#if !GB_NATIVE_ENGINE
    // Off Windows only GD's own 240 TPS can run several ticks in one update
    // (getModifiedDelta, hook_gjbasegamelayer.cpp). At another rate
    // Performance steps one tick per update, as Accuracy does, instead of
    // running at a fraction of the speed. GD 2.2091's tick loop runs them at
    // any rate (core/tick2209.hpp).
    bool const anyRate =
#if GB_GD2091_SITES
        tick2209::live();
#else
        false;
#endif
    if ((m_tps != 240.0 || s_oneTickEach) && !anyRate)
        return false;
#endif
    return m_lockDelta && m_lockDeltaMode == LockDeltaMode::Performance &&
           gb->isPlaying() && !SLRenderer::get()->isRecording();
}

// The first frame a recording dropped game time at, kept for Calculate
// (m_droppedTimeFrame): a later drop doesn't move it, so a checkpoint respawn
// that cuts a later one can't hide an earlier one still in the macro. Not for
// Absense's pathfinder, which records while it drives and lets go of wall
// clock on purpose (see the realtime cap below): no player was playing.
void GucciUpdater::noteDroppedTime() {
    if (GucciEngine::get()->isRecording() && !::Bot::get()->pathfinder().drivesGame() &&
        m_droppedTimeFrame == UINT32_MAX)
        m_droppedTimeFrame = this->getFrame();
}

// Silicate's "how many steps can we take in one VISUAL frame": the tick rate
// over GD's FPS cap (240 when it isn't set), at least 1. Dynamic pacing
// measures its own cap, so it is never multiplied.
int GucciUpdater::visualUpdateFactor() const {
    if (!m_useVisualUpdates || m_dynamicUpr)
        return 1;
    float fps = GameManager::get()->m_customFPSTarget;
    if (fps <= 10.0f)
        fps = 240.0f;
    return std::max(1, (int)m_tps / (int)fps);
}

// "Scale with the tick rate", on by default since 2026-11-01 under a new key
// (see m_useVisualUpdates). Read without getSavedValue's default, which would
// write the key into the save on a mere look; written outright, since Geode's
// setSavedValue writes nothing when the value equals what the key reads as,
// and to it a missing key reads as off - so an off would never stick.
static constexpr const char* kVisualUpdatesKey = "updater_visual_updates2";

bool GucciUpdater::savedVisualUpdates() {
    auto const& saved = Mod::get()->getSaveContainerConst();
    return !saved.contains(kVisualUpdatesKey) || saved[kVisualUpdatesKey].asBool().unwrapOr(true);
}

void GucciUpdater::saveVisualUpdates(bool on) {
    Mod::get()->getSaveContainer()[kVisualUpdatesKey] = on;
}

uint32_t GucciUpdater::nextTickFrame() const {
    // A tick's actions are stored at the frame it ends on; only the Classic
    // Pathfinder's runs keep them at the one it starts on (processQueuedButtons).
    auto* gb = GucciEngine::get();
    return this->getFrame() + (gb->fwAnalyzing && !gb->analyzerOwnsRun() ? 0 : 1);
}

std::optional<gucci::tickplan::Change> GucciUpdater::tpsChangeIn(uint32_t from, uint32_t last) const {
    auto* gb = GucciEngine::get();
    if (!gb->enabled || !gb->isPlaying())
        return std::nullopt;
    auto change = gb->replay.tpsChangeIn(this->nextTickFrame(), from, last);
#if !GB_NATIVE_ENGINE
    // A rate GD can't run here plays at 240 (setTps, which says so when the
    // change is handed over), so its ticks are that long.
    if (change && !portable_tps::runs(change->tps))
        change->tps = portable_tps::kGdTps;
#endif
    return change;
}

bool GucciUpdater::takeTpsChange() {
    uint32_t const next = this->nextTickFrame();
    auto const change = this->tpsChangeIn(next, next);
    if (change)
        this->setTps(change->tps);
    return change.has_value();
}

double GucciUpdater::nextTickDt() const {
    uint32_t const next = this->nextTickFrame();
    auto const change = this->tpsChangeIn(next, next);
    return change ? 1.0 / change->tps : this->getPhysicsDt();
}

uint32_t GucciUpdater::ticksAtOneRate(uint32_t atMost) const {
    uint32_t const next = this->nextTickFrame();
    if (atMost < 2)
        return atMost;
    auto const change = this->tpsChangeIn(next + 1, next + atMost - 1);
    return change ? change->tick - next : atMost;
}

void GucciUpdater::calculateSteps(float dt, float targetDt, bool goOn, int ran) {
    // Absense's pathfinder thinks, and puts earlier states back, while the
    // frame stands still (drawScene). cocos measures this frame's delta after
    // both, so that time is in `dt` -- but the level did not advance through
    // it, and paying for it in physics ticks turns a 100 ms slice into 24
    // ticks, those ticks into a slower frame, and so on. 0 whenever that
    // pathfinder is not running. Frame advance is left alone.
    if (m_frozenSeconds > 0.0 && !isPaused())
        dt = (float)std::max(0.0, (double)dt - m_frozenSeconds);

    dt += (float)m_tpsOverflow;

    float wantedDt = targetDt * std::fmin(getTimeWarp(), 1.0f);
    if (wantedDt == 0.0f)
        return;

    // Silicate caps a single frame's delta and says so. A frame this long means
    // the game hitched -- a level load, an alt-tab, a stall -- and the steps it
    // would produce are time the player never actually played. Recording
    // through one bakes that gap into the macro and it will not replay.
    // GucciBot had no cap, so a hitch silently became real ticks.
    constexpr float MAX_FRAME_DELTA = 1.0f;
    if (dt > MAX_FRAME_DELTA) {
        geode::log::warn(
            "[GucciBot] Dropped {:.2f}s of game time at frame {}: a {:.2f}s frame "
            "delta is past the {:.0f}s ceiling. A macro recorded through this will "
            "not replay -- the run skipped time a clean replay does not",
            dt - MAX_FRAME_DELTA, this->getFrame(), dt, MAX_FRAME_DELTA);
        dt = MAX_FRAME_DELTA;
        this->noteDroppedTime();
    }

    int steps = (int)std::floor(dt / wantedDt);
    // Silicate: the fixed cap, unless Dynamic UPR is measuring one
    // (runUpdates sets m_stepLimit from the last frame's tick cost).
    if (!m_realTime && !m_dynamicUpr)
        m_stepLimit = m_maxUPR;
    int stepLimit = (int)m_stepLimit;

    if (m_respawnTimer > 0)
        m_tpsOverflow = 0.0;

    stepLimit *= this->visualUpdateFactor();

    // Was gb->renderer.recording -- the legacy TTR renderer, which has been
    // unreachable since SLRenderer took over, so this read false forever and
    // the UPR step limit was being applied during renders. Silicate exempts
    // rendering from it deliberately.
    bool rendering = SLRenderer::get()->isRecording();
    int mostSteps = INT_MAX;
    if (!m_realTime && !rendering) {
        steps = std::min(steps, stepLimit);
        mostSteps = stepLimit;
    }

    // While Absense's pathfinder drives the game, one drawn frame runs at
    // most a thirtieth of a second of ticks (Absense's updater). No tick is
    // skipped or reordered; what is let go of is wall clock the frame could
    // not keep up with.
    int realtimeCap = 0;
    if (!rendering && !isPaused() && (::Bot::get()->pathfinder().drivesGame() || gucci::ai::job::holdsGame())) {
        realtimeCap = std::max(1, (int)(m_tps / 30.0));
        steps = std::min(steps, realtimeCap);
        mostSteps = std::min(mostSteps, realtimeCap);
    }

    m_tpsOverflow = dt - steps * wantedDt;

    // GucciBot (2026-12-22): with a TPS change of the macro among these ticks,
    // or on the one after them (a shorter one may still fit), the count goes by
    // each tick's own length, and what's left waits for the next frame. A
    // change used to end the frame where it was, and the time of the ticks it
    // had left was lost. A count after one of the frame's ticks (a render's)
    // has the last count's rest in `dt` on top of the frame's time, so this
    // goes by the time the first one had.
    static double frameTime = 0.0;
    if (ran == 0)
        frameTime = dt;
    if (uint32_t const next = this->nextTickFrame(); this->tpsChangeIn(next, next - ran + std::max(steps, 0))) {
        auto const ticks =
            tickplan::fit(frameTime, mostSteps, next, ran, wantedDt, m_tps, goOn,
                          [this](uint32_t from, uint32_t last) { return this->tpsChangeIn(from, last); });
        steps = ticks.count;
        m_tpsOverflow = std::max(0.0, frameTime - ticks.time);
    }
    if (realtimeCap != 0 && steps == realtimeCap)
        m_tpsOverflow = 0.0;
    // Measuring a level's difficulty: up to its next look, however long the
    // frame took (visual/meter.hpp).
    if (int const wanted = gucci::visual::Meter::get().ticks(this->getFrame()); wanted > 0) {
        steps = wanted;
        m_tpsOverflow = 0.0;
    }
    m_shouldRender = false;

    if (!m_realTime && !rendering) {
        if (steps == stepLimit) {
            // This used to zero the backlog outright, throwing away every tick
            // the step limit could not run. Silicate carries up to a quarter
            // second of it and only drops the excess, so a brief dip catches up
            // instead of losing time. Discarding it silently desynced a replay
            // from the run that recorded it.
            constexpr double MAX_CARRIED_OVERFLOW = 0.25;
            if (m_tpsOverflow > MAX_CARRIED_OVERFLOW) {
                geode::log::warn(
                    "[GucciBot] Dropped {:.3f}s of game time at frame {}: the "
                    "backlog is past the {:.2f}s that can be carried. A macro "
                    "recorded through this will not replay",
                    m_tpsOverflow - MAX_CARRIED_OVERFLOW, this->getFrame(),
                    MAX_CARRIED_OVERFLOW);
                m_tpsOverflow = MAX_CARRIED_OVERFLOW;
                this->noteDroppedTime();
            }
        }
    }

    // Frame advance: one tick at a time, in a level only (runUpdates holds
    // the rest); in the editor it does nothing (2.0.1).
    if (auto* pl = PlayLayer::get(); m_paused && !rendering && pl) {
        steps = 1;
        m_tpsOverflow = 0;
        m_shouldRender = true;
        pl->m_extraDelta = 0.0f;
    }

    totalStepCount = steps;
    estimatedStepCount = steps;

    // GucciBot (2026-12-22): the first of them runs next. Only when one does:
    // the bot can still be switched to recording in front of the change, which
    // cuts it from the macro.
    if (steps > 0 && ran == 0)
        this->takeTpsChange();
}

void GucciUpdater::breakLoop() {
    estimatedStepCount = 0;
    totalStepCount = 0;
    m_tpsOverflow = 0.0;
}

// Ported from Silicate's runFastLockDeltaUpdates 2026-09-21. GucciBot had the
// midhooks this relies on but no caller, because useFastLockDelta() was
// stubbed to false -- so every update, in playback and during the analyzer's
// capture alike, handed GD exactly one physics step.
//
// That matters beyond speed. GD does its own sub-stepping inside one update
// and parts of its physics live in that loop; a slope launch is one of them.
// Feeding it single steps from outside means the exit transition can be
// evaluated at a point where it never fires, which is why a capture could
// climb a slope and then fail to launch off it while a normal run launched
// fine.
static void runFastLockDelta(GucciUpdater& upd, std::function<void(float)> update,
                             float realDt) {
    auto* gb = GucciEngine::get();
    upd.m_allowedToProcessActions = false;

    auto const& queued = gb->replay.getCurrentQueuedInput();

    upd.calculateSteps(realDt * upd.getTimeWarp() * (float)upd.m_speedhack,
                       (float)upd.getPhysicsDt());

    if (!queued.has_value()) {
        // Nothing to land on: give GD the whole delta in one update.
        if (upd.estimatedStepCount >= 1) {
            upd.m_shouldRender = true;
            update(realDt * (float)upd.m_speedhack);
        }
        return;
    }

    // An input is coming: advance in one batch up to its frame, then take that
    // frame on its own so the input lands on exactly the tick it was recorded
    // on.
    int steps = upd.totalStepCount;
    while (steps > 0) {
        // GucciBot (2026-12-24): calculateSteps ends its count before a TPS
        // change, but a restart the macro makes in here starts ticks it never
        // counted. A change right after one still comes before its own tick.
        upd.takeTpsChange();
        auto const& input = gb->replay.getCurrentQueuedInput();
        uint64_t safeSteps = input.has_value()
                                 ? input->m_frame - upd.getFrame()
                                 : (uint64_t)steps;
        safeSteps = std::min(safeSteps, (uint64_t)upd.ticksAtOneRate((uint32_t)steps));
#if !GB_NATIVE_ENGINE
        // GucciBot (2026-12-22): the macro has just left 240 TPS, where GD
        // takes one tick per update off Windows (useFastLockDelta).
        if (!upd.useFastLockDelta())
            safeSteps = std::min(safeSteps, (uint64_t)1);
#endif
        // GucciBot (2026-12-22): a restart the macro makes comes before the
        // tick it's on, so the batch ends there (playOwnRestart).
        if (safeSteps > 0 && input.has_value() && safeSteps == input->m_frame - upd.getFrame() &&
            gb->replay.ownRestartAt(input->m_frame))
            safeSteps--;

        if (safeSteps > 0) {
            upd.estimatedStepCount = (int)safeSteps;
            if (steps - (int)safeSteps == 0)
                upd.m_shouldRender = true;
            update((float)(upd.getPhysicsDt() * (double)safeSteps));
            steps -= (int)safeSteps;
        }

        if (steps > 0) {
            upd.takeTpsChange();
            upd.estimatedStepCount = 1;
            upd.m_shouldRender = true;
            update(realDt * (float)upd.m_speedhack);
            steps -= 1;
        }
    }
}


static void
runSlowLockDelta(GucciUpdater& upd, std::function<void(float)> update, float realDt, bool calcSsb) {
    GJBaseGameLayer* pl = PlayLayer::get();
    if (!pl)
        pl = LevelEditorLayer::get();
    if (!pl)
        return;

#if !GB_NATIVE_ENGINE
    struct OneTickEach {
        bool const outer = s_oneTickEach;
        OneTickEach() { s_oneTickEach = true; }
        ~OneTickEach() { s_oneTickEach = outer; }
    } const oneTickEach;
#endif

    float newTfx =
        pl->m_player1 ? pl->timeForPos(
                            pl->m_player1->m_position, 0, pl->m_gameState.m_currentChannel, true, 0)
                      : upd.m_lastTfp;
    float ssbDelta = std::abs(newTfx - upd.m_lastTfp);
    if (!calcSsb || ssbDelta <= 0)
        ssbDelta = (float)upd.getPhysicsDt();
    upd.m_lastTfp = newTfx;

    upd.calculateSteps(realDt * upd.getTimeWarp() * upd.m_speedhack, ssbDelta, true);
    // After the count: the first tick may be the one the macro changes the
    // TPS on.
    float delta = (float)upd.getPhysicsDt();

    upd.m_shouldRender = false;

    bool changed = false;
    for (int i = 0; i < upd.estimatedStepCount - 1; i++) {
        update(delta);
        if (!((PlayLayer*)pl)->m_hasCompletedLevel && upd.estimatedStepCount > 0) {
            if (calcSsb && pl->m_player1) {
                float ntfx = pl->timeForPos(
                    pl->m_player1->m_position, 0, pl->m_gameState.m_currentChannel, true, 0);
                float sd = std::abs(ntfx - upd.m_lastTfp);
                if (sd <= 0)
                    sd = delta;
                upd.m_lastTfp = ntfx;
                // Not once the TPS changed inside this frame: its ticks aren't
                // all one length then, and the last count has the ones after
                // the change at theirs.
                if (!changed)
                    upd.calculateSteps(realDt * upd.getTimeWarp() * upd.m_speedhack, sd, true, i + 1);
            }
        }
        // GucciBot (2026-12-22): a TPS change on the next tick, before that
        // tick is given its length.
        if (upd.estimatedStepCount > 0 && upd.takeTpsChange()) {
            delta = (float)upd.getPhysicsDt();
            changed = true;
        }
    }

    upd.m_shouldRender = true;
    if (upd.estimatedStepCount > 0)
        update(delta);
}

void GucciUpdater::runUpdates(std::function<void(float)> update, float realDt, bool frozen) {
    auto* gb = GucciEngine::get();
    m_allowedToProcessActions = true;

#if GB_GD_CHECKPOINT_POLL
    // A practice checkpoint GD placed with its own code is saved between two
    // updates, where GucciBot saves its own (hooks/gd_checkpoints.hpp): one
    // placed since the last update here, and one placed inside an update
    // right after it, which with Lock delta on is the end of the very tick GD
    // placed it in (every update GD runs then holds one tick).
    gucci::gdcheckpoints::sync(PlayLayer::get());
    update = [inner = std::move(update)](float d) {
        inner(d);
        gucci::gdcheckpoints::sync(PlayLayer::get());
    };
#endif

    // fwAnalyzing is GucciBot's engine-wide "a headless simulation is running,
    // behave accordingly" flag -- it long outlived the analyzer it was named
    // after, and Pathfinder already borrows it. anticroom's analyzer has no
    // idea it exists, so it is kept in step here.
    //
    // This matters most at hook_gjbasegamelayer.cpp's input dispatch, which
    // looks inputs up at frame+1 during normal playback and at frame during a
    // simulation. Without this every input in one of the analyzer's legs fired a frame
    // late: the press on the click being measured had not happened yet on its
    // own frame, so the leg diverged from the capture by exactly one frame of
    // movement and the click was written off as desynced. Tight sections died
    // of it; sections with room absorbed it, which is why spam was worst.
    //
    // Pathfinder owns the flag while it is running -- don't fight it for it.
    if (!Pathfinder::get()->active)
        gb->fwAnalyzing = ::Bot::get()->frameWindow().running();

    // The path preview is redrawn once per drawn frame, after whatever this
    // frame ran, on every way out of here (frozen, paused, stepping, playing),
    // as Absense's updater does. It rebuilds only when the player has moved.
    struct PreviewAfterFrame {
        ~PreviewAfterFrame() {
            if (auto* pl = PlayLayer::get())
                TrajectoryPredictionService::get().updatePreview(pl);
        }
    } previewAfterFrame;

    if (frozen) {
        m_onlyRefresh = true;
        update(realDt);
        m_onlyRefresh = false;
        return;
    }

    // Batched stepping for anticroom's analyzer: run m_analysisBatch physics
    // steps in one pass instead of one per drawn frame, so a sweep finishes in
    // seconds rather than minutes. Ported from Silicate's updater, and placed
    // where Silicate places it -- ahead of the normal step calculation, which
    // it deliberately bypasses. m_analysisBatch is only ever non-zero for the
    // duration of one of the analyzer's stepping calls, so nothing else sees this path.
    // GD runs all m_analysisBatch ticks inside this one update: on Windows
    // through the physStepCount/restorePhysDt midhooks below, elsewhere
    // through the getModifiedDelta hook (hook_gjbasegamelayer.cpp) at GD's
    // own 240 TPS.
    //
    // GucciBot (2026-12-22): the ticks of one update are all one length, so a
    // TPS change in the macro splits the batch: the ticks before it, then the
    // ones from it on.
    if (m_analysisBatch > 0) {
        consumeStep();
        uint32_t left = m_analysisBatch;
        while (left > 0) {
            this->takeTpsChange();
            uint32_t const batch = this->ticksAtOneRate(left);
            left -= batch;
            totalStepCount = (int)batch;
            estimatedStepCount = (int)batch;
            m_tpsOverflow = 0.0;
            m_shouldRender = true;
            uint32_t updates = 1;
#if !GB_NATIVE_ENGINE
            // Off Windows at another rate GD takes one tick per update (see
            // getModifiedDelta), so the batch is that many updates of one tick.
            // GD 2.2091's tick loop runs the batch in one update at any rate,
            // as the midhooks do on 2.2081 (core/tick2209.hpp).
            bool const anyRate =
#if GB_GD2091_SITES
                tick2209::live();
#else
                false;
#endif
            if (m_tps != 240.0 && !anyRate) {
                updates = batch;
                estimatedStepCount = 1;
            }
#endif
            for (uint32_t i = 0; i < updates; i++) {
                update((float)(getPhysicsDt() * (batch / updates)));
                // A death ends the whole batch: the analyzer looks at the dead
                // state next, and nothing past it belongs to the leg.
                if (auto* dpl = PlayLayer::get(); !dpl || dpl->m_playerDied)
                    return;
            }
        }
        return;
    }

    GJBaseGameLayer* pl = PlayLayer::get();
    bool isPlayLayer = true;
    if (!pl) {
        pl = LevelEditorLayer::get();
        isPlayLayer = false;
    }

    if (!pl || (isPlayLayer && ((PlayLayer*)pl)->m_isPaused)) {
        // Safe mode marks an attempt on its ticks, and there are none here or
        // while frame advance holds (below). GucciBot (2026-12-24): so it
        // looks once per drawn frame there too.
        if (pl)
            gucci::safemode::markWithoutATick(true);
        m_tpsOverflow = 0.0;
        update(realDt);
        return;
    }

    // Frame advance doesn't hold a level that is closing. GD keeps it as
    // PlayLayer::get() through the fade to the menu, and holding the
    // scheduler froze that fade until frame advance was turned off (soak test
    // 2026-11-16, quitting through Assistant Access; the pause menu's exit
    // never got here, it comes through the m_isPaused branch above).
    // m_quittingLayer is set by the onQuit hook and cleared by the next
    // level's init.
    // GucciBot (2026-11-24, 2.0.1; Nigel: "ur call"): nor the editor. GD runs
    // the editor through this same update, so frame advance held the whole
    // scheduler there: an editor opened while it was on (a level's Edit, or
    // from the menus after a level left it on) had nothing in it moving, its
    // fade-in included. It holds a level only, and stays on for the next one.
    // (Its key and buttons work only in a level, and an editor playtest turns
    // it off as it starts, so nothing in the editor used it.)
    if (m_paused && isPlayLayer && !SLRenderer::get()->isRecording() &&
        pl != SLRenderer::get()->m_quittingLayer) {
        m_tpsOverflow = 0.0;
        m_respawnTimer = 0;
        if (consumeStep()) {
            m_shouldRender = true;
        } else {
            gucci::safemode::markWithoutATick(false);
            return;
        }
    }

    bool calcSsb = isPlayLayer && !((PlayLayer*)pl)->m_isPaused &&
                   !((PlayLayer*)pl)->m_hasCompletedLevel && pl->m_started && !pl->m_isPlatformer &&
                   m_ssbFix && SLRenderer::get()->isRecording() &&
                   // Silicate's third condition (ENGINE_AUDIT §1.7): the fix is
                   // an audio-timing compensation, so a render with no audio
                   // doesn't take it.
                   SLRenderer::get()->m_collectAudio;

    // SCBF: re-anchor the wall-clock -> tick map around this frame's ticks,
    // exactly where Silicate does it. Outside a splitting recording the map is
    // dropped, so it re-syncs from scratch when one starts.
    auto const startTime = std::chrono::high_resolution_clock::now();

    auto& live = scbf::LiveRecorder::get();
    bool const liveClock = isPlayLayer && live.splitting();
    if (liveClock)
        live.beginFrame(this->getFrame(), this->isPaused());
    else
        live.desync();

    if (m_lockDelta && isPlayLayer) {
        if (this->useFastLockDelta())
            runFastLockDelta(*this, update, realDt);
        else
            runSlowLockDelta(*this, update, realDt, calcSsb);
    } else {
        m_shouldRender = true;
        if (m_respawnTimer > 0) {
            m_tpsOverflow = 0.0;
            pl->m_extraDelta = 0.0;
        }
        update(realDt * m_speedhack);
    }

    // GucciBot (2026-12-24): with a tick rate of 1 at 0.01x the next tick is
    // minutes away. The level stood still to be looked at, and nothing marked
    // the attempt: that's done after a tick (hacks/safemode.cpp, postUpdate).
    if (m_lockDelta && isPlayLayer && totalStepCount == 0)
        gucci::safemode::markWithoutATick(false);

    if (liveClock)
        live.endFrame(this->getFrame());

    // Dynamic UPR, as Silicate does it: how long did each tick take this
    // frame, and so how many fit in one frame at the target rate.
    if (m_dynamicUpr && this->totalStepCount > 0) {
        auto const endTime = std::chrono::high_resolution_clock::now();
        double const secondsPerStep =
            std::chrono::duration<double>(endTime - startTime).count() / this->totalStepCount;
        double const dynamicDt = m_fpsTarget * secondsPerStep;
        if (std::isfinite(dynamicDt) && dynamicDt > 0.0)
            m_stepLimit = (uint32_t)std::max(1, (int)std::floor(1.0 / dynamicDt));
    }
}

// Silicate's findBestFrameCandidate. From here, step forward a tick at a
// time; on each, ask the trajectory how long the player survives if the next
// input (the opposite of what it is doing now) happens on that tick. Stop at
// the first tick that survives the survival threshold's share of the path
// length, or at the backstep limit, then step back to the best one seen.
void GucciUpdater::findBestFrameCandidate() {
    auto* pl = PlayLayer::get();
    if (!pl || !pl->m_player1 || !m_backwardsStepping)
        return;

    auto& traj = TrajectoryPredictionService::get();
    int const lookahead = std::clamp(GucciEngine::get()->pathLength, 1, 480);
    int const acceptable =
        (int)((float)lookahead * std::clamp(m_acceptablePrediction, 0.f, 1.f));

    this->setPaused(true);
    m_predicting = true;

    int best = -1;
    uint32_t bestFrame = this->getFrame();
    uint32_t iters = 0;
    uint32_t const maxIters = std::max<uint32_t>(1u, m_maxBackstepFrames);
    while (!pl->m_playerDied && iters < maxIters) {
        int const input = pl->m_player1->m_jumpBuffered ? -1 : 1;
        int const survived = traj.survivesFor(pl, pl->m_player1, lookahead, input);
        if (survived > best) {
            best = survived;
            bestFrame = this->getFrame();
        }
        if (best >= acceptable)
            break;

        this->stepOnce();
        CCScheduler::get()->update((float)this->getPhysicsDt());
        iters++;
    }

    uint32_t const steps = std::min(this->getFrame() - bestFrame, iters);
    if (steps > 0)
        this->backwardsStep((int)steps);

    m_predicting = false;
    log::info("[GucciBot] best tick: frame {} survives {}/{} ({} ticks searched)",
              bestFrame, best, lookahead, iters);
}

void GucciUpdater::userStepForward() {
    if (scbf::SubtickPreview::get().forward())
        m_stepOnce_ = true;
}

bool GucciUpdater::userStepBack() {
    if (scbf::SubtickPreview::get().back())
        return true;
    if (!m_backwardsStepping)
        return false;
    backwardsStep(1);
    return true;
}

void GucciUpdater::runFrozenTick() {
    if (m_frozenScheduledFunctions.empty())
        return;
    for (auto& fn : m_frozenScheduledFunctions)
        fn(0.0f);
    runUpdates(
        [](float dt) {
            CCDirector::sharedDirector()->getScheduler()->update(dt);
        },
        0.0f,
        true);
    m_frozenScheduledFunctions.clear();
}

void GucciUpdater::backwardsStep(int n) {
    m_paused = true;
    if (n <= 0 || !keepsStepBacks())
        return;

    auto* pl = PlayLayer::get();
    auto* gb = GucciEngine::get();
    if (!pl)
        return;

    for (int i = 0; i < n - 1; i++)
        gb->practiceFix.dropLastStoredFrame();

    if (!gb->practiceFix.canRestoreState())
        return;

    gb->practiceFix.m_loadCheckpoint = true;
    gb->practiceFix.m_isBackstep = true;
    pl->resetLevel();
    gb->practiceFix.m_loadCheckpoint = false;
}

// The only thing that sets the game's audio pitch, once a drawn frame
// (drawScene, below), as Silicate does. Hacks > Engine's "Audio pitch follows
// speed" is m_speedhackAudio. A second switch used to set the same pitch from
// an FMODAudioEngine::update hook, but it never put the pitch back when it was
// off, so either switch alone did nothing; the two were merged 2026-10-29.
void GucciUpdater::updateAudioSpeedhack() {
    FMOD::ChannelGroup* master;
    FMODAudioEngine::get()->m_system->getMasterChannelGroup(&master);
    if (master)
        master->setPitch(m_speedhackAudio ? (float)m_speedhack : 1.0f);
}

// 2026-09-05: none of the raw midhooks/hooks below used to check
// GucciEngine::enabled at all -- harmless for as long as `enabled` was
// unconditionally forced true at every launch, but the ToastyReplay Lite
// check in initialize() means `enabled` can genuinely stay false for a
// whole session, and Nigel
// caught it in-game: autoclicker (and everything else these drive) kept
// working with the notification up. These are raw SafetyHook midhooks
// and a direct CCActionManager::update replacement -- they run
// unconditionally once installed, completely independent of the
// GB7CCScheduler/GB7CCDirector path below that already respected
// `enabled` correctly. Added the same guard to all six.
#if GB_NATIVE_ENGINE // Windows midhooks and raw addresses (core/platform.hpp)
static void physDtMidhook(SafetyHookContext& ctx) {
    auto* pl = GJBaseGameLayer::get();
    if (!pl)
        return;
    auto* gb = GucciEngine::get();
    if (!gb->enabled)
        return;
    auto& upd = gb->updater;
    if (upd.m_onlyRefresh)
        return;
    ctx.xmm1.f64[0] *= upd.m_tps / 60.0;
    ctx.rip += 0x08;
}
#endif

#if GB_NATIVE_ENGINE // Windows midhooks and raw addresses (core/platform.hpp)
static void physStepCountMidhook(SafetyHookContext& ctx) {
    auto* gb = GucciEngine::get();
    if (!gb->enabled)
        return;
    auto& upd = gb->updater;
    // m_analysisBatch bypass ported from anticroom's source 2026-09-21: that
    // build has it on both of these and ours did not. While the analyzer is
    // running a batched step, GD must be left to do its own sub-stepping for
    // that multiplied dt rather than be forced to a single-step count.
    bool fastBypass = upd.useFastLockDelta() || !upd.m_lockDelta ||
                      upd.m_analysisBatch > 0;
    if (!fastBypass && PlayLayer::get())
        return;
    ctx.rdx = 2 - upd.estimatedStepCount;
}
#endif

#if GB_NATIVE_ENGINE // Windows midhooks and raw addresses (core/platform.hpp)
static void restorePhysDtMidhook(SafetyHookContext& ctx) {
    auto* gb = GucciEngine::get();
    if (!gb->enabled)
        return;
    auto& upd = gb->updater;
    // m_analysisBatch bypass ported from anticroom's source 2026-09-21: that
    // build has it on both of these and ours did not. While the analyzer is
    // running a batched step, GD must be left to do its own sub-stepping for
    // that multiplied dt rather than be forced to a single-step count.
    bool fastBypass = upd.useFastLockDelta() || !upd.m_lockDelta ||
                      upd.m_analysisBatch > 0;
    if (!fastBypass && PlayLayer::get())
        return;
    // GucciBot (2026-12-21): the level time of the update's ticks, for all GD
    // animates with it (saws, particles, area effects, color changes). It
    // left slow motion out, so with Lock delta off those ran at full speed
    // through a slow-motion part; GD's own value has it.
    ctx.xmm9.f64[0] = upd.getTickTime() * upd.estimatedStepCount;
}
#endif

// Before each tick's physics: the back-step store. On Windows a midhook at the
// top of GD's step calls it (earlyUpdate; stepStart on GD 2.2091); elsewhere
// keepStepBackState below, right before GD's update.
static void tickStartWork(bool inUpdate = true) {
    auto* gb = GucciEngine::get();
    if (!gb->enabled)
        return;
    auto& upd = gb->updater;
    if (upd.m_onlyRefresh)
        return;
    auto* pl = PlayLayer::get();
    if (!pl)
        return;
    gucci::runaway::tickTop(pl);  // before the state is kept
    // None from inside GD's end animation (2026-12-27): a state there has the
    // player locked just before the spot that starts it, without the animation,
    // so a step back to one left the player there for good. The newest one is
    // the tick before, and GD starts its animation again from there.
    if (!pl->m_playerDied && !pl->m_levelEndAnimationStarted && upd.keepsStepBacks() &&
        !SLRenderer::get()->isRecording()) {
        // Absense's pathfinder asks for a frame only every few ticks while it
        // searches (Silicate's m_storeEvery); otherwise every tick, as always.
        uint32_t const every = gb->practiceFix.m_storeEvery;
        if (every > 1 && (upd.getFrame() % every) != 0)
            return;
        CheckpointObject* cp = pl->createCheckpoint();
        if (!cp)
            return;
        cp->retain();
        if (upd.m_logFrameIncrements)
            logFrameIncrement("earlyUpdateMidhook(saveState)", upd.getFrame(), pl->m_player1);
        // The backstep store only -- NOT saveState, which also files a
        // practice checkpoint (see saveBackstepFrame).
        //
        // Labelled getFrame(), as Silicate does. This runs before the tick's
        // physics, so the state here is the one the counter already names --
        // the same moment and label as a practice checkpoint placed between
        // ticks (storeCheckpoint), which restores exactly. It was labelled
        // getFrame() + 1, so every restored frame came back with the counter
        // a tick ahead of the player.
        gb->practiceFix.saveBackstepFrame(cp, upd.getFrame(), inUpdate);
    }
}
#if GB_NATIVE_ENGINE || GB_GD2091_SITES // Windows midhooks and raw addresses (core/platform.hpp)
static void earlyUpdateMidhook(SafetyHookContext&) {
    tickStartWork();
}
#endif
#if GB_GD2091_SITES
// GucciBot (2026-12-22): GD 2.2091 fills the store at the top of the step too
// (core/gd_addresses.hpp, kStepStart). It was filled from processCommands,
// after GD had moved the level's clock and the waiting spawn delays on for the
// tick, so every step back left both a tick ahead of the frame it went to: a
// trigger with a delay then fired a tick early, a tick more for each step back
// (Step back, Prevent death, and the Pathfinder's Search, whose macro is
// played without the steps back). While the midhook isn't in GD's code,
// keepStepBackState fills the store. Sites live in a deque: the pointer stays
// good.
static MidhookSite const* s_stepStartSite = nullptr;
static bool stepStartLive() {
    return s_stepStartSite && s_stepStartSite->hook && s_stepStartSite->hook.enabled();
}
#endif

#if !GB_NATIVE_ENGINE
// GucciBot (2026-12-22): the same fault on Mac and phones, which have no
// midhook at the top of GD's step: kept from processCommands, the state had the
// level's clock and the waiting spawn delays a tick ahead of its frame, and a
// trigger with a delay fired a tick early for each step back (measured on GD
// 2.2081 with this engine: 1, 1 and 5 ticks after one, ten at once and five
// single ones). So it's kept right before GD's update, which runs one tick
// there (runSlowLockDelta, gdUpdateSteps): between two updates, where practice
// checkpoints are taken too. Only the later ticks of an update that holds
// several (Calculate's batches, Performance) still come from processCommands.
void GucciUpdater::keepStepBackState() {
#if GB_GD2091_SITES
    if (stepStartLive())
        return;
#endif
    auto* pl = PlayLayer::get();
    // Without these GD's update runs no tick. It counts the timer down before
    // it looks at it (getModifiedDelta), so at 1 the tick does run: that is the
    // first one after every reset that loads a state. Left out (2026-12-24),
    // each further step back of a row, and each further death taken back, was
    // still a tick ahead.
    if (!pl || !pl->m_started || pl->m_resumeTimer > 1)
        return;
    if (pl->m_playerDied || !keepsStepBacks() || SLRenderer::get()->isRecording())
        return;
    // Kept before an update that then ran no tick after all (no time was due):
    // the state now is the newer one.
    auto& pf = GucciEngine::get()->practiceFix;
    if (!pf.m_storedFrames.empty() && pf.m_storedFrames.back().owned && pf.m_storedFrames.back().frame == getFrame())
        pf.dropLastStoredFrame();
    tickStartWork(false);
}

// This tick's state is there already.
static bool stepBackStateKept() {
    auto* gb = GucciEngine::get();
    auto const& kept = gb->practiceFix.m_storedFrames;
    return !kept.empty() && kept.back().frame == gb->updater.getFrame();
}
#endif

// GucciBot (2026-12-22): as GD's processCommands begins, on every build: what
// this tick's number is (core/running_tick.hpp), and for a macro under the
// start rules, the random numbers the tick draws from (seedGdRandom).
//
// They were set a tick ahead in tickSettledWork at first. That's the end of
// the tick on Windows and the middle of it elsewhere, before its collisions
// and triggers: a macro recorded on one drew, on the other, the numbers of the
// tick after, every time. Here all builds are at the same point of the same
// tick, and none has counted it yet.
//
// The delayed spawns have fired by now. They draw on with what the tick before
// left, which is the same everywhere too, and is put back with a checkpoint.
static void tickCommandsWork() {
    auto* gb = GucciEngine::get();
    auto* pl = PlayLayer::get();
    if (!gb->enabled || !pl || pl->m_playerDied)
        return;
    auto& upd = gb->updater;
    gucci::runaway::tickTop(pl);  // GD places the player in its sections next
    upd.m_runningTick.note(pl->m_gameState.m_totalTime, upd.getFrame());
    if (gb->replay.seedsGdRandom())
        gb->replay.seedGdRandom(upd.getFrame());
}

#if GB_NATIVE_ENGINE
// Elsewhere GBPortableTick (below) calls it, in the same hook.
class $modify(GBTickCommands, GJBaseGameLayer) {
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        tickCommandsWork();
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};
#endif

static char gamemodeChar(PlayerObject* p) {
    if (!p)
        return 'C';
    if (p->m_isRobot)
        return 'R';
    if (p->m_isSpider)
        return 'X';
    if (p->m_isSwing)
        return 'G';
    if (p->m_isShip)
        return 'H';
    if (p->m_isBall)
        return 'B';
    if (p->m_isBird)
        return 'U';
    if (p->m_isDart)
        return 'V';
    return 'C';
}

static void classifyOrbTouchForCapture(PlayerObject* player, bool& outDash, bool& outNonDash) {
    outDash = false;
    outNonDash = false;
    if (!player || !player->m_touchingRings)
        return;
    for (auto* obj : CCArrayExt<GameObject*>(player->m_touchingRings)) {
        if (!obj)
            continue;
        auto type = obj->m_objectType;
        if (type == GameObjectType::DashRing || type == GameObjectType::GravityDashRing) {
            outDash = true;
            continue;
        }
        switch (type) {
        case GameObjectType::YellowJumpRing:
        case GameObjectType::PinkJumpRing:
        case GameObjectType::GravityRing:
        case GameObjectType::GreenRing:
        case GameObjectType::RedJumpRing:
        case GameObjectType::DropRing:
        case GameObjectType::SpiderOrb:
        case GameObjectType::CustomRing:
        case GameObjectType::TeleportOrb:
            outNonDash = true;
            break;
        default:
            break;
        }
    }
}

// What reads a tick's moves and physics once they are done: the pathfinder's
// bookkeeping, the World's ledger, the player copies, and Prevent Death's
// look-ahead. tickSettledWork calls it in place; GD 2.2091 calls it at the end
// of the step instead (GBTickEnd2091 below).
static void afterFinishedTick(GJBaseGameLayer* pl) {
    auto* gb = GucciEngine::get();
    auto& upd = gb->updater;
    // Absense's pathfinder, after every real tick (Absense's frame
    // midhook, same order): its own bookkeeping, then the World's
    // ledger of the tick that just ran (so a start kept at this tick
    // finds it), then the look-ahead's copies are set up from the real
    // player again. Only while it runs -- normal play pays nothing.
    // (Not a tick the judge is playing for real: that path is put
    // back afterwards and is none of the pathfinder's business.)
    // The AI pilot's jobs too (src/ai/job.hpp): the ledger learns
    // every real tick while one holds the game, so its starts at ticks
    // the game has left find their World (SIM_API.md section 13).
    if (auto& apf = ::Bot::get()->pathfinder(); apf.isRunning() && !absense::judge::active()) {
        apf.afterLiveTick();
        world::World::afterRealTick(pl, (int)upd.getFrame());
        ::Bot::get()->trajectory().realStateChanged();
    } else if (gucci::ai::job::holdsGame() && !absense::judge::active()) {
        world::World::afterRealTick(pl, (int)upd.getFrame());
        ::Bot::get()->trajectory().realStateChanged();
    } else if (!absense::judge::active()) {
        // The same copies serve the path preview and the look-aheads
        // below (analysis/trajectory.cpp): once they exist they take
        // the real player afresh after every tick too.
        TrajectoryPredictionService::get().onRealTick();
    }

    // Prevent Death > Use trajectory instead (Silicate, same spot):
    // look four ticks ahead holding what each player holds, and pause
    // before a death rather than stepping back after one. Silicate's
    // auto-flip here runs every tick whether or not a death was
    // predicted, which would queue a flip each tick; it only runs on
    // a predicted death here, which is what the option says. Not while
    // Absense's pathfinder drives the game (Absense skips it then too):
    // its dead ends are its own to go back from, and a pause stops it.
    if (upd.m_preventDeath && upd.m_fullGamePrediction && !upd.m_predicting &&
        !::Bot::get()->pathfinder().drivesGame() && !absense::judge::active() &&
        !gucci::legacy::on()) { // (the copies move by GD's own physics)
        if (auto* pll = PlayLayer::get()) {
            auto& traj = TrajectoryPredictionService::get();
            auto check = [&](PlayerObject* p, bool p2) {
                if (!p)
                    return;
                int const survived = traj.survivesFor(pll, p, 4, 0);
                if (survived < 0 || survived >= 4)
                    return;
                upd.setPaused(true);
                if (upd.m_autoFlipOnDeath) {
                    // The side that moves p (see sideFor): the raw p2
                    // flipped the other player under Flip 2-Player
                    // Controls outside platformer.
                    pl->queueButton(1, !p->m_jumpBuffered, gb->replay.sideFor(pl, p2), 0.0);
                    upd.setPaused(false);
                }
            };
            check(pl->m_player1, false);
            if (pl->m_gameState.m_isDualMode)
                check(pl->m_player2, true);
        }
    }
}

// After each tick's physics, the settled point: the frame counter and all
// that hangs off it. On Windows the frameUpdate midhook calls it; elsewhere
// GBPortableTick below.
static void tickSettledWork() {
    auto* gb = GucciEngine::get();
    if (!gb->enabled)
        return;
    auto& upd = gb->updater;
    auto* pl = GJBaseGameLayer::get();
    if (!pl || pl->m_resumeTimer > 0)
        return;

    if (!pl->m_playerDied) {
        if (PlayLayer::get()) {
            // THE settled point -- this exact spot, before incrementFrame().
            // getFrame() still reads the frame whose physics just finished, and
            // the live player state is that frame's completed state, so a
            // checkpoint taken here matches the label it gets filed under.
            // Calculate and Pathfinder both used to capture from their own
            // tick()s instead (after incrementFrame, before the new frame's
            // physics), which paired every checkpoint with a label one frame
            // ahead of its position and made every restore lose a frame of X.
            // Same bug the deferred capture right above this already fixes for
            // GD's own practice checkpoints. Don't move these back into tick().
            if (Pathfinder::get()->active) {
                Pathfinder::get()->serviceSettledCapture();
                Pathfinder::get()->serviceAgencyProbe();
            }

            upd.incrementFrame();
            if (upd.m_logFrameIncrements)
                logFrameIncrement("frameUpdateMidhook", upd.getFrame(), pl->m_player1);
            if (tickprobe::armed && pl->m_player1) {
                auto* p = pl->m_player1;
                auto const it = p->m_holdingButtons.find(static_cast<int>(PlayerButton::Jump));
                tickprobe::current[upd.getFrame()] = tickprobe::Sample{
                    p->m_position.x,
                    p->m_position.y,
                    (float)p->m_yVelocity,
                    p->getRotation(),
                    it != p->m_holdingButtons.end() && it->second,
                    p->m_isOnGround,
                    gamemodeChar(p),
                    tickprobe::lastDt,
                    tickprobe::lastSplit,
                    pl->m_extraDelta,
                    (uint8_t)((p->m_jumpBuffered ? 1 : 0) | (p->m_stateRingJump ? 2 : 0) |
                              (p->m_stateRingJump2 ? 4 : 0) | (p->m_ringJumpRelated ? 8 : 0) |
                              (p->m_touchedRing ? 16 : 0) | (p->m_isUpsideDown ? 32 : 0) |
                              (p->m_wasJumpBuffered ? 64 : 0)),
                    (uint8_t)std::min<unsigned>(255, p->m_touchingRings ? p->m_touchingRings->count() : 0),
                    tickprobe::lastPushes,
                    tickprobe::lastReleases,
                };
                if (pl->m_gameState.m_isDualMode && pl->m_player2) {
                    auto* q = pl->m_player2;
                    auto& smp = tickprobe::current[upd.getFrame()];
                    auto const jt = q->m_holdingButtons.find(static_cast<int>(PlayerButton::Jump));
                    smp.dual = true;
                    smp.x2 = q->getPositionX();
                    smp.y2 = q->getPositionY();
                    smp.yVel2 = (float)q->m_yVelocity;
                    smp.mode2 = gamemodeChar(q);
                    smp.flags2 = (uint8_t)(((jt != q->m_holdingButtons.end() && jt->second) ? 1 : 0) |
                                           (q->m_isOnGround ? 2 : 0) | (q->m_isUpsideDown ? 4 : 0));
                }
                tickprobe::lastDt = 0.f;
                tickprobe::lastSplit = false;
                tickprobe::lastPushes = 0;
                tickprobe::lastReleases = 0;
            }
            if (upd.m_pauseAtFrame != 0 && upd.getFrame() >= upd.m_pauseAtFrame) {
                upd.m_pauseAtFrame = 0;
                upd.setPaused(true);
                upd.breakLoop();
            }

            // Silicate's trail buffer records here too: both players' hitboxes,
            // once per settled frame, while the player is alive.
            ::Bot::get()->trailBuffer().saveTick(pl);
            // GucciBot (2026-10-23): and Calculate's Leg Trail, each tick of a
            // test run (inline; one flag unless a run is drawing a leg).
            ::Bot::get()->frameWindow().noteLegTick(pl);

#if !GB_GD2091_SITES
            afterFinishedTick(pl);
#endif
        }

        bool shouldCapturePath = gb->isRecording() || (gb->isPlaying() && !gb->fwAnalyzing);
        if (shouldCapturePath) {
            auto* plr = PlayLayer::get();
            auto& samples = gb->replay.m_pathSamples;
            uint32_t frame = upd.getFrame();
            // Not past the end of the level: the frame counter runs on behind
            // the end screen, and every sample added there marked the path
            // dirty, so the whole file (a MB on a long level) was written
            // again on every tick until the level was left.
            bool const ended = plr && (plr->m_levelEndAnimationStarted || plr->m_hasCompletedLevel);
            if (plr && plr->m_player1 && frame >= samples.size() && !ended) {
                auto* p1 = plr->m_player1;
                MacroPathSample smp;
                smp.p1x = p1->m_position.x;
                smp.p1y = p1->m_position.y;
                smp.p1XVel = p1->m_playerSpeed;
                smp.p1YVel = (float)p1->m_yVelocity;
                smp.p1Rot = p1->getRotation();
                smp.p1OnGround = p1->m_isOnGround;
                smp.p1UpsideDown = p1->m_isUpsideDown;
                smp.p1Dashing = p1->m_isDashing;
                classifyOrbTouchForCapture(p1, smp.p1OrbDash, smp.p1OrbNonDash);
                smp.gamemode1 = gamemodeChar(p1);

                if (plr->m_gameState.m_isDualMode && plr->m_player2) {
                    auto* p2 = plr->m_player2;
                    smp.hasP2 = true;
                    smp.p2x = p2->m_position.x;
                    smp.p2y = p2->m_position.y;
                    smp.p2XVel = p2->m_playerSpeed;
                    smp.p2YVel = (float)p2->m_yVelocity;
                    smp.p2Rot = p2->getRotation();
                    smp.p2OnGround = p2->m_isOnGround;
                    smp.p2UpsideDown = p2->m_isUpsideDown;
                    smp.p2Dashing = p2->m_isDashing;
                    classifyOrbTouchForCapture(p2, smp.p2OrbDash, smp.p2OrbNonDash);
                    smp.gamemode2 = gamemodeChar(p2);
                }
                samples.resize(frame + 1);
                samples[frame] = smp;
                if (!gb->isRecording())
                    gb->replay.m_pathSamplesDirty = true;
            }
        }

        if (gb->replay.m_pathSamplesDirty && gb->isPlaying() && !gb->fwAnalyzing) {
            auto* plr = PlayLayer::get();
            if (plr && plr->m_hasCompletedLevel) {
                gb->replay.savePathSamplesNow();
                gb->replay.m_pathSamplesDirty = false;
            }
        }
    }

    // A per-tick [DIAG] line used to go to Geode's log here during playback.
    // The slope log's per-tick line below has every field it had, so it went.

    // fwCkptCreatedThisFrame stays: Pathfinder sets it, it is not analyzer
    // state. The fwTick() call that used to follow is gone with GucciBot's
    // analyzer -- anticroom's ticks from the UI draw instead.
    gb->fwCkptCreatedThisFrame = false;
    if (Pathfinder::get()->active)
        Pathfinder::get()->tick();
    // Draws anticroom's markers and HUD. Called every frame regardless of
    // whether the analyzer is running, matching Silicate -- render() also
    // tears its own nodes down when there is nothing to show. Its nodes have
    // their own IDs ("framewindow-markers"/"framewindow-hud"), so they do not
    // collide with GucciBot's own FrameWindowOverlay.
    ::Bot::get()->frameWindow().render(PlayLayer::get());

    bool slRender = SLRenderer::get()->isRecording();
    if (gb->isPlaying() || slRender) {
        // fwAnalyzing and fwState belonged to GucciBot's own analyzer, which
        // was deleted in 1.8 -- they have been stuck false ever since, so the
        // CALC tag stopped being emitted and this log silently became
        // PLAY-only. That is why a slope bug in the new analyzer had to be
        // chased through the .path sidecar instead of just diffing CALC
        // against PLAY here. Wired to anticroom's analyzer, scoped to its
        // capture pass so legs do not flood the file.
        bool const acCapturing = ::Bot::get()->frameWindow().capturing();
        bool logIt = slRender || !gb->analyzerOwnsRun() || acCapturing;
        if (logIt) {
            auto* plr = PlayLayer::get();
            if (plr && plr->m_player1) {
                auto* p = plr->m_player1;
                bool hold = false;
                if (plr->m_uiLayer)
                    hold = plr->m_uiLayer->m_p1Jumping || plr->m_uiLayer->m_p1TouchId != -1;
                char mode = p->m_isRobot    ? 'R'
                            : p->m_isSpider ? 'X'
                            : p->m_isSwing  ? 'G'
                            : p->m_isShip   ? 'H'
                            : p->m_isBall   ? 'B'
                            : p->m_isBird   ? 'U'
                            : p->m_isDart   ? 'V'
                                            : 'C';
                // The frame a slope launch is decided. On a normal run GD moves
                // m_slopeVelocity into m_yVelocity here, clears m_currentSlope
                // and stamps m_slopeEndTime; under the analyzer's capture none
                // of that happens and the player never leaves the ground.
                // Dumping every field the statediff table knows about, on both
                // runs, is the only way to see which one actually differs --
                // the dozen in the line below do not contain the answer.
                if (p->m_wasOnSlope && !p->m_isOnSlope) {
                    auto const tag = slRender ? "REND"
                                              : (gb->analyzerOwnsRun() ? "CALC" : "PLAY");
                    slopeLog(fmt::format("--- {}-SLOPEEXIT f={} ---", tag, upd.getFrame()));
                    for (auto const& fl : gucci::fwPlayerFieldDump(p))
                        slopeLog(fmt::format("{}-FIELD f={} {}", tag, upd.getFrame(), fl));
                }

                slopeLog(fmt::format("{} f={} x={:.3f} y={:.3f} xs={:.3f} ys={:.3f} rot={:.3f} "
                                     "g={} flip={} dash={} mode={} hold={} steps={} ovf={:.4f} "
                                     "rs={} ckpt={} fast={} q={} "
                                     "onS={} wasS={} sVel={:.4f} preSV={:.4f} colS={} ang={:.2f} "
                                     "st={:.3f} et={:.3f} curS={} cc={} pc={}",
                                     slRender ? "REND"
                                              : (gb->analyzerOwnsRun() ? "CALC" : "PLAY"),
                                     upd.getFrame(),
                                     (double)p->m_position.x,
                                     (double)p->m_position.y,
                                     (double)p->m_playerSpeed,
                                     (double)p->m_yVelocity,
                                     (double)p->getRotation(),
                                     p->m_isOnGround ? 1 : 0,
                                     p->m_isUpsideDown ? 1 : 0,
                                     p->m_isDashing ? 1 : 0,
                                     mode,
                                     hold ? 1 : 0,
                                     upd.estimatedStepCount,
                                     (double)upd.m_tpsOverflow,
                                     upd.m_respawnTimer,
                                     gb->fwCkptCreatedThisFrame ? 1 : 0,
                                     upd.useFastLockDelta() ? 1 : 0,
                                     gb->replay.getCurrentQueuedInput().has_value() ? 1 : 0,
                                     p->m_isOnSlope ? 1 : 0,
                                     p->m_wasOnSlope ? 1 : 0,
                                     (double)p->m_slopeVelocity,
                                     (double)p->m_yVelocityBeforeSlope,
                                     p->m_isCollidingWithSlope ? 1 : 0,
                                     (double)p->m_slopeAngle,
                                     (double)p->m_slopeStartTime,
                                     (double)p->m_slopeEndTime,
                                     p->m_currentSlope ? 1 : 0,
                                     gucci::slopediag::g_checkCalls,
                                     gucci::slopediag::g_postCalls));
            }
        }
    }
    gucci::slopediag::g_checkCalls = 0;
    gucci::slopediag::g_postCalls = 0;

    // The autoclicker queues real buttons. Firing one inside an analyzer leg
    // would put an input into the run that the macro never contained, and the
    // window measured from it would be meaningless. Analyzer wins.
    // Its lanes are the players themselves (autoclicker.cpp reads
    // m_player1/m_player2), so each is queued on the side that moves that
    // player (see sideFor).
    if (auto* pll = PlayLayer::get(); pll && !gb->analyzerOwnsRun()) {
        auto res = Autoclicker::get()->processTick();
        bool const side1 = gb->replay.sideFor(pll, false);
        bool const side2 = gb->replay.sideFor(pll, true);
        for (bool down : res.p1)
            pll->queueButton(1, down, side1, 0.0);
        for (bool down : res.p2)
            pll->queueButton(1, down, side2, 0.0);
    }
}
#if GB_NATIVE_ENGINE // Windows midhooks and raw addresses (core/platform.hpp)
static void frameUpdateMidhook(SafetyHookContext&) {
    tickSettledWork();
}
#endif

class $modify(GB7CCScheduler, CCScheduler) {
    // The one engine hook an MCP-only test launch keeps (core/mcp_only.hpp):
    // it carries Assistant Access's calls, and steps straight through to GD.
    static void onModify(auto& self) {
        gucci::mcponly::keep(self);
    }

    void update(float dt) override {
        auto* gb = GucciEngine::get();
        // Anything the MCP socket thread queued runs here and nowhere else,
        // before the engine touches anything. Unconditional on purpose: a
        // tool has to be able to look at the game (and switch `enabled` on)
        // even when the engine is standing down.
        if (mcp::Server::get()->running())
            mcp::Server::get()->pump();
        // The queues (tools/queue.hpp) step here too, before frame advance or
        // a stand-down can hold the rest of the update back. Not inside other
        // work (an update run from inside this one, or from a tool).
        if (!mcp::Server::get()->held())
            gucci::queue::frame();
        // A scheduler update run from inside this one (a checkpoint refresh,
        // a step) is not a place for a tool (mcp::Server::Hold).
        mcp::Server::Hold mcpHold;
        if (gb->updater.m_onlyRefresh || !gb->enabled || gucci::mcponly::launch()) {
            CCScheduler::update(dt);
            return;
        }
        gb->updater.runUpdates(
            [this](float d) {
                this->CCScheduler::update(d);
            },
            dt,
            false);
    }
};

class $modify(GB7CCDirector, CCDirector) {
    void drawScene() {
        // Switched off (core/bot_switch.hpp). On Windows this hook is out with
        // the rest; where imgui-cocos draws from drawScene (macOS, Android)
        // every drawScene hook has to stay in, so this one steps aside. The
        // work below the check had nothing left to do: the switch waited for
        // a render to finish and put Click Between Frames back first.
        if (botswitch::takenOut())
            return CCDirector::drawScene();
        // First, before the enabled check: a render that finished (or failed)
        // on the encode thread is torn down here, on the game thread.
        SLRenderer::get()->finishStop();
        // Silicate's "leave the level when the render finishes": stop() raises
        // the flag, and this -- the game thread, before anything draws --
        // acts on it.
        if (auto* sl = SLRenderer::get(); sl->m_shouldQuit) {
            sl->m_shouldQuit = false;
            // Not a level that is already leaving (2.0.1): a render its quit
            // (or an Edit exit, hooks/hook_edit_exit.cpp) stopped finishes
            // during the fade, while GD still answers PlayLayer::get() with
            // that level, and GD's onQuit has no guard against running twice
            // (2.2081 Windows, 0x3babb0), so the level could be quit a second
            // time, or on the way to the editor.
            if (auto* quitPl = PlayLayer::get(); quitPl && quitPl != sl->m_quittingLayer)
                quitPl->onQuit();
        }
        // Pause/restore Click Between Frames around recording and playback.
        // Every frame rather than in setMode, because several callers set the
        // mode field directly. One compare unless the mode changed.
        GucciEngine::get()->syncInputMods();
        // The sub-tick preview draws, hides itself, and steps the tick when a
        // press lands mid-tick. Before the enabled check so it can hide.
        scbf::SubtickPreview::get().update(PlayLayer::get());

        auto* gb = GucciEngine::get();
        if (!gb->enabled)
            return CCDirector::drawScene();

        gb->scheduler.update(this->getDeltaTime());
        gb->updater.updateAudioSpeedhack();

        auto* pl = PlayLayer::get();
        gucci::runaway::serviceFrame(pl);

        auto* sl = SLRenderer::get();
        // A render outlives its level when the level goes by any way other
        // than the onQuit hook (which stops it): with no level to draw nothing
        // is captured again, but the render stayed on, the Render card showing
        // "Rendering" with a frozen frame count until Stop was pressed.
        if (sl->isRecording() && (pl != sl->m_layer || sl->m_layerGen != sl->m_levelGen))
            sl->flushAndStop(!pl ? "its level is gone (closed some way other than the quit button)"
                                 : "another level opened");
        if (sl->m_shouldStart)
            sl->startIfQueued();
        if (pl && sl->isRecording() && !pl->m_isPaused && pl->m_started) {
            float dt = sl->getDt();
            // Backpressure, as Silicate does it: if every slot in the readback
            // ring is still waiting on the encoder, don't advance the game this
            // frame -- show the preview and wait. The frame is captured once a
            // slot frees up, so a slow encode slows the render down instead of
            // losing frames.
            //
            // This replaced m_halting, a flag left over from the synchronous
            // pipeline: update() set it after every capture and the encode loop
            // cleared it once the frame was written. The async port (d433c7f,
            // build 2026-09-22-l) removed that encode loop and with it the only
            // per-frame clear, so after the first frame the game froze for the
            // rest of the render. That shipped in the 2.alpha.1 pre-release.
            if (!sl->tryBeginFrame()) {
                sl->displayPreview();
                this->m_pobOpenGLView->swapBuffers();
                gb->updater.runFrozenTick();
                return;
            }
            // The intro card, if one is on: its frames are captured with the
            // game held still, so the level starts right after it.
            if (sl->tickIntro(pl)) {
                sl->displayPreview();
                // CCDirector::drawScene counts its frames here; this branch
                // replaces it, so it counts them itself. Hitborders rebuild
                // once a counted frame: uncounted, a render kept drawing its
                // first frame's borders for the whole video.
                ++m_uTotalFrames;
                this->m_pobOpenGLView->swapBuffers();
                gb->updater.runFrozenTick();
                return;
            }
            // Then, once, the level's starting frame (frame 0, 0.00%), also
            // with the game held still -- only for a render that began at
            // the level's start (SLRenderer::levelStartDue). anticroom's
            // markers and HUD are drawn on each tick (tickSettledWork), and
            // none has run yet at frame 0, so they're drawn for it here: the
            // video's first frame has them, as every frame after it does.
            if (sl->levelStartDue(pl)) {
                ::Bot::get()->frameWindow().render(pl);
                sl->captureLevelStart();
                sl->displayPreview();
                ++m_uTotalFrames;  // as the intro's frame above
                this->m_pobOpenGLView->swapBuffers();
                gb->updater.runFrozenTick();
                return;
            }
            if (!m_bPaused)
                m_pScheduler->update(dt);
            if (m_pNextScene)
                this->setNextScene();
            sl->update(pl);
            sl->displayPreview();
            ++m_uTotalFrames;  // as the intro's frame above
            this->m_pobOpenGLView->swapBuffers();
            gb->updater.runFrozenTick();
            return;
        }

        if (!pl) {
            // AI jobs that work outside a level too (finding a level online,
            // leaving one level to open another).
            if (gucci::ai::job::busy())
                (void)gucci::ai::job::tick();
            return CCDirector::drawScene();
        }

        // The legacy TTR capture loop ran from here. It was gated on
        // gb->renderer.recording, which SLRenderer never sets, so it has been
        // dead since the Silicate renderer took over; SLRenderer drives its own
        // capture. Removed with legacy_renderer in 2.0.


        if (gb->fwAnalyzing && !pl->m_isPaused && pl->m_started) {
            if (!m_bPaused)
                m_pScheduler->update(sl->getDt());
            if (m_pNextScene)
                this->setNextScene();
            if (m_pRunningScene)
                m_pRunningScene->visit();
            ++m_uTotalFrames;  // as the render's frames above
#if GB_IMGUI_FROM_DRAWSCENE
            // imgui-cocos's drawScene hook is inside this one and this branch
            // never calls through: without this, on Android and macOS, the
            // menu, the Calculate box and Calculate's tick (gucci::ui::frame)
            // were skipped on every frame this branch took (a run, unpaused),
            // so the capture "never started". Drawn where Windows and iOS
            // draw it (swapBuffers): just before the swap.
            if (ImGuiCocos::get().isInitialized())
                ImGuiCocos::get().drawFrame();
#endif
            this->m_pobOpenGLView->swapBuffers();
            gb->updater.runFrozenTick();
            return;
        }

        // Absense's pathfinder does a slice of its work here, before the frame
        // is drawn; a restore it asked for runs in the frozen tick right after,
        // so the next slice starts from the restored state. The time it stood
        // still is taken back out of this frame's delta (calculateSteps).
        // Absense's CCDirector::drawScene, same order.
        // A start asked for from the pause menu or from the level's
        // beginning is carried out here, before this frame's slice.
        absense::servicePendingStart();
        // GucciBot (2026-12-25): a search begun just now plays its first ticks
        // in this same frame. Click Between Frames has to be paused before
        // them, not from the next frame on.
        gb->syncInputMods();
        // And the restart a macro loaded inside a running attempt needs, when
        // that attempt started the wrong way for it (seedRunningAttempt).
        gb->replay.restartToPlay();
        gb->updater.m_frozenSeconds = 0.0;
        bool absPathfinding = false;
        auto const frameT0 = std::chrono::steady_clock::now();
        auto msSince = [](std::chrono::steady_clock::time_point t) {
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t)
                .count();
        };
        double sliceMs = 0.0, restoreMs = 0.0;
        if (auto& apf = ::Bot::get()->pathfinder(); apf.isRunning()) {
            absPathfinding = true;
            apf.tick();
            sliceMs = msSince(frameT0);
            auto const t1 = std::chrono::steady_clock::now();
            gb->updater.runFrozenTick();
            restoreMs = msSince(t1);
            gb->updater.m_frozenSeconds = std::min((sliceMs + restoreMs) / 1000.0, 1.0);
        }
        // GucciBot (2026-11-15): the Pathfinder's "Show the search", drawn
        // from what the slice just left (absense/glue.hpp). Read only.
        absense::searchViewFrame();
        // The AI pilot's job, a slice of at most its budget (10 ms by
        // default): the game stays responsive while the AI simulates, and
        // the time is taken out of the frame's delta like the search's.
        if (gucci::ai::job::busy()) {
            double const aiMs = gucci::ai::job::tick();
            gb->updater.m_frozenSeconds = std::min(gb->updater.m_frozenSeconds + aiMs / 1000.0, 1.0);
        }

        CCDirector::drawScene();
        gb->updater.runFrozenTick();

        if (absPathfinding) {
            double const total = msSince(frameT0);
            ::Bot::get()->pathfinder().noteFrameCost(std::max(0.0, total - sliceMs - restoreMs),
                                                     restoreMs);
        }
    }
};

constexpr int ACTIONMGR_UPDATE_OFFSET = 0x38B90;
static void (*actionMgrOrig)(void*, float) = nullptr;

static void actionMgrHook(void* self, float dt) {
    auto* gb = GucciEngine::get();
    if (!gb->enabled) {
        if (actionMgrOrig)
            actionMgrOrig(self, dt);
        return;
    }
    auto& upd = gb->updater;
    if (upd.m_onlyRefresh)
        return;
    if (actionMgrOrig)
        actionMgrOrig(self, dt);
}

#if GB_NATIVE_ENGINE // Windows midhooks and raw addresses (core/platform.hpp)
$execute {
    // Another bot is enabled that patches these same addresses (Silicate),
    // or that GucciBot can't run beside: leave the game's code alone.
    if (standDownBot())
        return;
    util_midhook(geode::base::get() + 0x237A7C, "physDt", physDtMidhook);
    util_midhook(geode::base::get() + 0x237DCE, "physStepCount", physStepCountMidhook);
    util_midhook(geode::base::get() + 0x238F6E, "restorePhysDt", restorePhysDtMidhook);
    util_midhook(geode::base::get() + 0x237E42, "earlyUpdate", earlyUpdateMidhook);
    util_midhook(geode::base::get() + 0x238BAA, "frameUpdate", frameUpdateMidhook);

    actionMgrOrig =
        reinterpret_cast<void (*)(void*, float)>(geode::base::getCocos() + ACTIONMGR_UPDATE_OFFSET);
    (void)Mod::get()->hook(
        reinterpret_cast<void*>(geode::base::getCocos() + ACTIONMGR_UPDATE_OFFSET),
        &actionMgrHook,
        "CCActionManager::update",
        tulip::hook::TulipConvention::Fastcall);

    // Through util_patch, so the master switch can take them out and put
    // them back (core/bot_switch.hpp); with it saved off they wait unplaced.
    util_patch(geode::base::get() + 0x23B4EA, std::vector<uint8_t>(24, 0x90), "nop 0x23B4EA");
    util_patch(geode::base::get() + 0x4cd95c, std::vector<uint8_t>(19, 0x90), "nop 0x4cd95c");
    util_patch(geode::base::get() + 0x3B994C, {0xeb, 0x5e}, "jmp 0x3B994C");
    util_patch(geode::base::get() + 0x3BA508, std::vector<uint8_t>(5, 0x90), "nop 0x3BA508");

    if (g_patchFailures)
        geode::log::error("[GucciBot] {} of {} binary patches FAILED to apply", g_patchFailures, g_patchAttempts);
}
#endif

#if GB_GD2091_SITES
namespace gucci::tick2209 {

    // GD's update reads the time warp at +0x330 (0x3408df) for its own count;
    // gdSteps takes it from the bindings' field, so the two must agree.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
    static_assert(offsetof(GJBaseGameLayer, m_gameState) + offsetof(GJGameState, m_timeWarp) == 0x330,
                  "GD 2.2091's update reads the time warp at +0x330");
#pragma clang diagnostic pop

    namespace {
        PatchSite const* s_stepCountSite = nullptr;
    }

    // Placed, or waiting only because GucciBot was switched off at launch
    // (util_patch registers it either way; setEngineCodeIn places it later).
    bool available() {
        return s_stepCountSite && (s_stepCountSite->patch || !engineCodeWantedAtLaunch());
    }

    bool live() {
        return s_stepCountSite && s_stepCountSite->patch && s_stepCountSite->patch->isEnabled();
    }

    // GD 2.2091's own count, step by step as its code at 0x3408df..0x34091d
    // does it (read from the executable): the delta times 60 (0x340847),
    // over min(timeWarp, 1) as a double, times 4, rounded as a float
    // (roundf), at least 1, truncated to an int. Only for updates GucciBot
    // doesn't drive; the bot's own updates take its count.
    uint32_t gdSteps(double delta, float timeWarp) {
        float const m = timeWarp < 1.0f ? timeWarp : 1.0f;  // minss: the second operand unless the first is smaller
        double x = delta * 60.0;
        x = x / (double)m;
        x = x * 4.0;
        float const r = std::roundf((float)x);
        float const s = 1.0f > r ? 1.0f : r;  // maxss with 1.0 first
        if (!(s >= 1.0f) || !(s < 1.0e6f))
            return 1;  // GD's own result here would be nonsense (NaN or inf); one step, never 0
        return (uint32_t)(int)s;
    }

} // namespace gucci::tick2209

// GD 2.2091 (Geode 6): the same four jobs as the 2.2081 patches above, at
// Silicate 1.1.2's addresses, each checked byte for byte first
// (core/gd_addresses.hpp says where every number comes from). 2.2091 needs
// nine patches for them. Then the tick loop's one patch (core/tick2209.hpp):
// GD's update takes its step count from tick2209::g_stepCount.
$execute {
    if (standDownBot())
        return;
    using namespace gucci::gdaddr::v2091;
    for (auto const* p : {&kResetLevelVariables, &kRestartKey, &kFullRestartKey, &kStartPosRestartKey,
                          &kStartPosCycleKey, &kStartPosCycleReset, &kResetLevelHeld, &kResumeAndRestartP1,
                          &kResumeAndRestartP2})
        util_guarded_patch(geode::base::get() + p->offset, p->expect, p->write, p->name);

    // Silicate 1.1.2's step-count patch, except that it stops at 0x340915
    // instead of 0x340921 (core/tick2209.hpp says why): the count goes where
    // GD's roundf call would have left it, as a float in xmm0.
    std::vector<uint8_t> stepCount = {
        0x48, 0xbf,              // mov rdi, imm64
        0, 0, 0, 0, 0, 0, 0, 0,  // &tick2209::g_stepCount
        0xf3, 0x0f, 0x2a, 0x07,  // cvtsi2ss xmm0, dword ptr [rdi]
        0xeb, 0x15,              // jmp 0x340915 (0x340900 + 0x15)
    };
    uint64_t const countAt = reinterpret_cast<uint64_t>(&gucci::tick2209::g_stepCount);
    std::memcpy(&stepCount[2], &countAt, sizeof(countAt));
    uintptr_t const at = geode::base::get() + kUpdateStepCount.offset;
    util_guarded_patch(at, kUpdateStepCount.expect, std::move(stepCount), kUpdateStepCount.name);
    gucci::tick2209::s_stepCountSite = patchSiteAt(at);
    if (gucci::tick2209::s_stepCountSite)
        geode::log::info("[GucciBot] GD 2.2091 tick loop: the step-count patch is {}",
                         gucci::tick2209::live() ? "in" : "waiting (GucciBot is switched off)");
    else
        geode::log::warn("[GucciBot] GD 2.2091 tick loop: no step-count patch; 240 TPS, or 162 and up only");

    // The top of every tick's step: the back-step store (tickStartWork).
    uintptr_t const top = geode::base::get() + kStepStart.offset;
    util_guarded_midhook(top, kStepStart.expect, kStepStart.name, earlyUpdateMidhook);
    for (auto const& site : midhookSites())
        if (site.address == top)
            s_stepStartSite = &site;

    if (g_patchFailures)
        geode::log::error("[GucciBot] {} of {} binary patches FAILED to apply (GD 2.2091)", g_patchFailures,
                          g_patchAttempts);
}
#endif

#if !GB_NATIVE_ENGINE
// Off Windows, actionMgrHook's rule as a Geode hook: no action manager pass on
// a refresh-only tick. resetLevel runs one such tick after a checkpoint
// respawn (hook_playlayer.cpp), and GD's respawn is a CCCallFunc, so that tick
// starts from inside CCActionManager::update. Running the action manager
// again in it re-entered the pass; the inner one ends by clearing the current
// target, and the outer one then read through it. That was the macOS crash on
// respawning to a checkpoint (Nigel, 2026-10-15: SIGSEGV at 0x20 in
// CCActionManager::update), and likely the Android practice-death crash (#20).
// Windows never re-entered, because its hook skips refresh ticks.
class $modify(GBPortableActionManager, CCActionManager) {
    void update(float dt) {
        auto* gb = GucciEngine::get();
        if (gb->enabled && gb->updater.m_onlyRefresh)
            return;
        CCActionManager::update(dt);
    }
};

// Off Windows there are no midhooks inside GJBaseGameLayer::update, so the
// per-tick work hangs off processCommands, which GD calls once for every
// physics tick (bound on every platform). Off Windows the rate is 240, or one
// GD runs as one physics step per tick (core/portable_tps.hpp).
class $modify(GBPortableTick, GJBaseGameLayer) {
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
#if GB_GD_CHECKPOINT_POLL
        // A practice checkpoint GD placed at the end of the last tick, inside
        // an update that went on for more ticks (Lock delta off, Calculate's
        // batches), which the look after the update would find too late
        // (hooks/gd_checkpoints.hpp). Nothing to do with Lock delta on: one
        // tick an update, so the look after the update found it.
        if (!GucciEngine::get()->updater.m_onlyRefresh)
            gucci::gdcheckpoints::syncInTick(PlayLayer::get());
#endif
#if GB_GD2091_SITES
        gucci::tick2209::g_halfTicksRun += isHalfTick ? 1u : 2u;  // for GD's own second update (tick2209.hpp)
        if (!stepStartLive() && !stepBackStateKept())  // else done at the top of this step (stepStart)
            tickStartWork();
#else
        if (!stepBackStateKept())  // before GD's update (keepStepBackState), unless this isn't its first tick
            tickStartWork();
#endif
        tickCommandsWork();
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        tickSettledWork();
    }
};
#endif

#if GB_GD2091_SITES
// GucciBot (2026-12-22): the end of a tick on GD 2.2091. GBPortableTick's
// tickSettledWork runs in the middle of a step there (GD calls processCommands
// before the triggers' timers, the moves and the player's physics), and what
// afterFinishedTick feeds has to see the tick finished: the World's ledger
// kept half-moved objects, and the copies started from a player one tick back
// under this tick's number. GD's update ends every step with
// processCheckpoints (0x3417fd in 2.2091; 0x238b8c in 2.2081, right before the
// frameUpdate midhook's place), after which nothing more happens in that step,
// so this is the midhook's moment under the midhook's conditions. The frame
// counter already moved in this step, so it reads the same as it does there.
class $modify(GBTickEnd2091, PlayLayer) {
    void processCheckpoints() {
        gucci::legacy::show(m_player1); // GD's own rule for two balls comes after the players; the older rules have the last word
        PlayLayer::processCheckpoints();
        if (!GucciEngine::get()->enabled || m_resumeTimer > 0 || m_playerDied || PlayLayer::get() != this)
            return;
        afterFinishedTick(this);
    }
};
#endif
