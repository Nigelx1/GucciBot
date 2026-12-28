#include "core/GucciBot.hpp"
#include "analysis/ac/cbf.hpp"
#include "analysis/ac/framewindow.hpp"
#include "analysis/trajectory.hpp"
#include "hacks/player_box.hpp"
#include "legacy/game.hpp"
#include "hooks/gd_checkpoints.hpp"
#include "hooks/pause_hold.hpp"
#include "hooks/util_midhook.hpp"
#include "core/gd_addresses.hpp"
#include "core/runaway.hpp"
#include "core/tick2209.hpp"
#include "absense/compat/bot.hpp"
#include "absense/trajectory/trajectory.hpp"
#include "mcp/tickprobe.hpp"
#include "trailbuf/trailbuf.hpp"
#include <Geode/Geode.hpp>
#include <Geode/modify/PlayerObject.hpp>
using namespace geode::prelude;

using namespace gucci;

// GD quantises y-velocity to a fixed 0.001 step. Above the macro's recorded
// tick rate that is coarser than the simulation, so the extra ticks buy
// nothing. Silicate scales the step down by the ratio ("High TPS Precision").
static constexpr double kVanillaQuantum = 0.001;

#if GB_GD2091_SITES
// GD 2.2091: both rounding midhooks (below) are in. With only one, or only the
// setter half, the switch would give a physics that's neither GD's nor High
// TPS precision's, so it does nothing then. Sites live in a deque: the
// pointers stay good.
static MidhookSite const* s_roundUp = nullptr;
static MidhookSite const* s_roundDown = nullptr;
static bool yVelocityRoundLive() {
    return s_roundUp && s_roundDown && s_roundUp->hook && s_roundUp->hook.enabled() && s_roundDown->hook &&
           s_roundDown->hook.enabled();
}
bool gucci::tick2209::highTpsReady() {
    return yVelocityRoundLive();
}
#endif

static double yVelocityQuantum() {
#if GB_NATIVE_ENGINE || GB_GD2091_SITES
    auto* gb = GucciEngine::get();
#if GB_GD2091_SITES
    if (!yVelocityRoundLive())
        return kVanillaQuantum;
#endif
    if (!gb->updater.m_highTpsPrecision || !gb->enabled)
        return kVanillaQuantum;
    double const tps = gb->updater.m_tps;
    double ref = gb->replay.m_initialTPS;
    if (!(ref > 0.0))
        ref = 240.0;
    if (!(tps > ref))
        return kVanillaQuantum;
    return kVanillaQuantum * (ref / tps);
#else
    // Windows only for now. GD rounds y-velocity again inside
    // PlayerObject::updateJump and reads the rounded value on from there;
    // only the Windows midhooks below reach that. With just the setter half
    // the switch gave a third physics here, the same as neither Windows with
    // it on nor GD, so off Windows it does nothing (the menu greys it out and
    // says so) and GD's own rounding stands.
    return kVanillaQuantum;
#endif
}

static double quantise(double value, double quantum) {
    double const whole = std::trunc(value);
    double const frac = value - whole;
    if (frac == 0.0)
        return value;
    return whole + std::round(frac / quantum) * quantum;
}

// ENGINE_AUDIT §1.3. setYVelocity below only catches the writes that go
// through the setter; GD also rounds y-velocity inline, and Silicate catches
// that with this midhook -- quantise the value in xmm1 to the finer step and
// jump past GD's own 0.001 rounding. Until 2026-09-27 GucciBot had only the
// setter half, so High TPS Precision did half of what it says.
#if GB_NATIVE_ENGINE // Windows midhooks and raw addresses (core/platform.hpp)
static void yVelocityRoundMidhook(SafetyHookContext& ctx) {
    double const quantum = yVelocityQuantum();
    if (quantum >= kVanillaQuantum)
        return;
    ctx.xmm1.f64[0] = quantise(ctx.xmm1.f64[0], quantum);
    ctx.rip = geode::base::get() + 0x38c34d;
}
#endif

#if GB_NATIVE_ENGINE // Windows midhooks and raw addresses (core/platform.hpp)
$execute {
    util_midhook(geode::base::get() + 0x38c315, "yVelocityRound", yVelocityRoundMidhook);
}
#endif

#if GB_GD2091_SITES
// GD 2.2091 (Geode 6): 2.209 inlined one of PlayerObject::update's two
// levelFlipping() checks, so the levelFlipping hook below (no level flip in
// the editor) only covers the other one. Silicate 1.1.2's guarded midhook at
// the inlined check (src/hooks/PlayerObject.cpp; GPL-3, credit peony): in the
// editor, go on where GD's own "not flipping" branch goes. Placed only if
// GD's code there is what Silicate found (core/gd_addresses.hpp).
static void inlinedLevelFlippingMidhook(SafetyHookContext& ctx) {
    if (LevelEditorLayer::get())
        ctx.rip = geode::base::get() + gucci::gdaddr::v2091::kInlinedLevelFlippingNo;
}

$execute {
    using namespace gucci::gdaddr::v2091;
    util_guarded_midhook(geode::base::get() + kInlinedLevelFlipping.offset, kInlinedLevelFlipping.expect,
                         kInlinedLevelFlipping.name, inlinedLevelFlippingMidhook);
}

// GD 2.2091: the same job at the two spots GD's rounding is in there
// (core/gd_addresses.hpp), both going on at the store (0x4ea5e0).
static void yVelocityRound2091(SafetyHookContext& ctx) {
    double const quantum = yVelocityQuantum();
    if (quantum >= kVanillaQuantum)
        return;
    ctx.xmm1.f64[0] = quantise(ctx.xmm1.f64[0], quantum);
    ctx.rip = geode::base::get() + gucci::gdaddr::v2091::kYVelocityStore.offset;
}

$execute {
    if (standDownBot())
        return;
    using namespace gucci::gdaddr::v2091;
    // The store both go on at, first: without it neither goes in.
    if (!util_expect_bytes(geode::base::get() + kYVelocityStore.offset, kYVelocityStore.expect,
                           kYVelocityStore.name, false))
        return;
    uintptr_t const up = geode::base::get() + kYVelocityRoundUp.offset;
    uintptr_t const down = geode::base::get() + kYVelocityRoundDown.offset;
    util_guarded_midhook(up, kYVelocityRoundUp.expect, kYVelocityRoundUp.name, yVelocityRound2091);
    util_guarded_midhook(down, kYVelocityRoundDown.expect, kYVelocityRoundDown.name, yVelocityRound2091);
    for (auto const& site : midhookSites()) {
        if (site.address == up)
            s_roundUp = &site;
        else if (site.address == down)
            s_roundDown = &site;
    }
}
#endif

// Congregation slope diagnostic, see engine_updater.cpp.
namespace gucci::slopediag {
    extern int g_postCalls;
    void log(std::string const& line);
}

class $modify(GB7PlayerObject, PlayerObject) {
    // gucci_tick_probe: the jump pushes and releases the real player 1 takes,
    // counted per tick (the probe's sample reads and clears them).
    bool pushButton(PlayerButton button) {
        if (tickprobe::armed && button == PlayerButton::Jump) {
            if (auto* ppl = PlayLayer::get(); ppl && this == ppl->m_player1 && tickprobe::lastPushes < 255)
                tickprobe::lastPushes++;
        }
        if (button == PlayerButton::Jump && gucci::legacy::moves(this)) {
            gucci::legacy::click(this, true);
            bool const did = PlayerObject::pushButton(button);
            gucci::legacy::show(this);
            return did;
        }
        return PlayerObject::pushButton(button);
    }
    bool releaseButton(PlayerButton button) {
        if (tickprobe::armed && button == PlayerButton::Jump) {
            if (auto* ppl = PlayLayer::get(); ppl && this == ppl->m_player1 && tickprobe::lastReleases < 255)
                tickprobe::lastReleases++;
        }
        if (button == PlayerButton::Jump && gucci::legacy::moves(this)) {
            gucci::legacy::click(this, false);
            bool const did = PlayerObject::releaseButton(button);
            gucci::legacy::show(this);
            return did;
        }
        return PlayerObject::releaseButton(button);
    }

    // Splits one physics tick into sub-steps so an input can land BETWEEN
    // them, which is what makes sub-tick (CBF) frame windows mean anything.
    // Ported from Silicate 2026-09-20. Without it the CBF engine still armed
    // and the analyzer still reported sub-tick numbers, but no tick was ever
    // actually split -- every "sub-tick" leg was really a whole-frame leg, so
    // the fractions it printed were measuring nothing.
    //
    // Only player 1 drives this; player 2 is stepped from inside the same
    // loop, and m_p2Handled tells the p2 update to stand down for that tick.
    // anticroom's CBF split, as of the 2026-09-26 source drop.
    //
    // The tick used to be carved into a queue of sub-steps that this function
    // popped one at a time. It is now split exactly once, at the fraction of
    // the tick the input actually landed on: advance by `lead`, settle
    // collisions, fire the input, advance by the `rest`. One split point per
    // tick is all an input ever needed, and it removes a loop whose exit
    // condition depended on two separate engine flags.
    bool cbfSplitUpdate(float stepDelta) {
        auto* eng = cbf::Engine::get();
        // GJBaseGameLayer rather than PlayLayer, so the split also runs in an
        // editor playtest. checkCollisions lives on GJBaseGameLayer anyway.
        auto* pl = GJBaseGameLayer::get();
        if (!pl || this != pl->m_player1)
            return false;
        if (eng->m_midStep)
            return false;

        eng->m_p2Handled = false;

        if (!eng->beginTick()) {
            eng->m_p1Split = false;
            eng->m_p2Split = false;
            return false;
        }

        // Player 2 only exists for this purpose in dual mode.
        PlayerObject* p2 = pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr;
        bool const tickGround = SLSettings::get()->frameWindow.cbfTickGround;

        eng->m_p1Split = cbf::canSplit(this, tickGround);
        eng->m_p2Split = cbf::canSplit(p2, tickGround);  // false for a null p2
        // GucciBot (2026-10-23): a tick Calculate's 2-player fixes armed for
        // one player (a 2-player level) splits only a player whose own input
        // waits on it. The other one takes the plain tick it took in the
        // capture; split, its step was cut in two around a click that isn't
        // its own (anticroom's antics-counter beta.4 changelog; no source).
        // Every other tick splits both, as before. Outside a dual (no p2)
        // player 1 splits as before too: it is the only player then, and it
        // isn't settled whether GD hands a player-2 press to it there - if it
        // does, that press moves player 1, and leaving it unsplit would put
        // every sub-tick test of it on the tick edge.
        // The engine keeps each held click by the button side it queues
        // (Engine::fire hands GD that side), so a player's own click is the
        // side that moves it: the other side in a classic 2-player level with
        // Flip 2-Player Controls on (sideFor; GD flips it there, 2026-10-23).
        auto& rs = gucci::GucciEngine::get()->replay;
        bool const oneSplit = eng->splitsOnePlayer();
        bool const p1Side = oneSplit && rs.sideFor(pl, false);
        bool const p2Side = oneSplit ? rs.sideFor(pl, true) : true;
        if (oneSplit && p2) {
            eng->m_p1Split = eng->m_p1Split && eng->hasPendingFor(p1Side);
            eng->m_p2Split = eng->m_p2Split && eng->hasPendingFor(p2Side);
        }
        // GucciBot (2026-10-23): what such a tick did, one verbose log line
        // each, to check it by: in a dual the measured player is split (when
        // it can be) and its click held for the split, and the other player
        // is neither - its click on the tick played on the tick edge.
        if (oneSplit && SLSettings::get()->frameWindow.verbose)
            gucci::fwEngineLog(fmt::format(
                "[fw][split] frame {}: sub-tick test of a player {} click at {:.4f} of "
                "the tick ({}): split player 1 {}, player 2 {}; clicks held for the "
                "split: player 1 {}, player 2 {}",
                eng->tickFrame(), rs.sideMovesPlayer2(pl, eng->tickPlayer() == 1) ? 2 : 1, eng->fraction(),
                p2 ? "dual" : "no dual", eng->m_p1Split ? "yes" : "no",
                eng->m_p2Split ? "yes" : "no", eng->hasPendingFor(p1Side) ? "yes" : "no",
                eng->hasPendingFor(p2Side) ? "yes" : "no"));
        eng->m_p1Pos = this->getPosition();
        eng->m_p2Pos = p2 ? p2->getPosition() : cocos2d::CCPoint{};

        bool const p1OnGround = this->m_isOnGround;
        bool const p2OnGround = p2 && p2->m_isOnGround;

        // Upstream's note, kept: this stays as two multiplies. Deriving `rest`
        // as stepDelta - lead drifts by a float ulp and desyncs old macros.
        float const lead = stepDelta * static_cast<float>(eng->fraction());
        float const rest = stepDelta * static_cast<float>(1.0 - eng->fraction());

        eng->m_midStep = true;
        eng->m_shipRotAccum = 0.f;
        eng->m_shipRotAccumP2 = 0.f;
        eng->m_shipRotHeld = true;

        auto const settle = [&](PlayerObject* p, bool wasOnGround) {
            // GD drops ground contact after the first half of the tick.
            if (tickGround && ((p->m_yVelocity < 0) ^ p->m_isUpsideDown))
                p->m_isOnGround = wasOnGround;

            // On a slope the collision pass needs the full step, off one it
            // needs none -- same rule as before, now in one place.
            bool const slope = p->m_isOnSlope && !p->m_isDart;
            pl->checkCollisions(p, slope ? stepDelta : 0.f, true);
            p->updateRotation(lead);
            cbf::resetCollisionLog(p);
        };

        eng->m_rotationDelta = lead;
        if (eng->m_p1Split) {
            PlayerObject::update(lead);
            playerbox::hold(this);
            settle(this, p1OnGround);
        }
        if (eng->m_p2Split) {
            p2->update(lead);
            settle(p2, p2OnGround);
        }

        eng->fire();

        eng->m_rotationDelta = rest;
        PlayerObject::update(eng->m_p1Split ? rest : stepDelta);
        playerbox::hold(this);
        if (p2)
            p2->update(eng->m_p2Split ? rest : stepDelta);

        eng->m_shipRotHeld = false;
        if (eng->m_shipRotAccum != 0.f) {
            PlayerObject::updateShipRotation(eng->m_shipRotAccum);
            eng->m_shipRotAccum = 0.f;
        }
        if (p2 && eng->m_shipRotAccumP2 != 0.f) {
            p2->updateShipRotation(eng->m_shipRotAccumP2);
            eng->m_shipRotAccumP2 = 0.f;
        }

        eng->m_p2Handled = p2 != nullptr;
        eng->endTick();  // also clears m_midStep
        return true;
    }

    void update(float dt) {
        auto& upd = GucciEngine::get()->updater;
        auto& traj = TrajectoryPredictionService::get();
        bool const real = !traj.ownsPreviewPlayer(this);

        if (real)
            upd.m_lastPlayerX = upd.m_currentPlayerX;

        if (real && !gucci::runaway::beforeMove(this, dt))
            return;

        if (real && gucci::legacy::moves(this)) {
            // The older rules have no clicks between two ticks: such a one
            // counts at the tick's start.
            if (auto* pl = PlayLayer::get(); pl && this == pl->m_player1)
                if (auto* eng = cbf::Engine::get(); eng->beginTick()) {
                    eng->fire();
                    eng->endTick();
                }
            gucci::legacy::update(this, [&] { PlayerObject::update(dt); });
            gucci::runaway::afterMove(this);
            upd.m_currentPlayerX = this->getPositionX();
            return;
        }

        // Player 2 was already stepped inside player 1's split loop this tick.
        if (auto* eng = cbf::Engine::get(); eng->m_p2Handled && !eng->m_midStep) {
            if (auto* pl = PlayLayer::get(); pl && this == pl->m_player2) {
                eng->m_p2Handled = false;
                return;
            }
        }

        // Simulated players are never split: a fork exists to answer one
        // question about physics, and splitting its ticks would change the
        // physics it is being asked about.
        if (tickprobe::armed && real) {
            if (auto* ppl = PlayLayer::get(); ppl && this == ppl->m_player1)
                tickprobe::lastDt += dt;
        }
        if (real && this->cbfSplitUpdate(dt)) {
            gucci::runaway::afterMove(this);
            upd.m_currentPlayerX = this->getPositionX();
            if (tickprobe::armed) {
                if (auto* ppl = PlayLayer::get(); ppl && this == ppl->m_player1)
                    tickprobe::lastSplit = true;
            }
            return;
        }

        PlayerObject::update(dt);
        playerbox::hold(this);

        if (real)
            gucci::runaway::afterMove(this);
        if (real)
            upd.m_currentPlayerX = this->getPositionX();
        // Absense's look-ahead steps its copies with the delta the real game
        // used (a no-op when it has no copies).
        if (real && !::Bot::get()->trajectory().isFakePlayer(this))
            ::Bot::get()->trajectory().setDelta(dt);
    }

    // While a tick is split, rotation must advance by the SUB-step delta and
    // measure from the position the tick started at -- otherwise the player
    // visibly spins by a full tick's worth on every sub-step.
    void updateRotation(float t) {
        auto* eng = cbf::Engine::get();
        auto* pl = PlayLayer::get();

        if (pl && !eng->m_midStep && eng->m_p1Split && this == pl->m_player1) {
            PlayerObject::updateRotation(eng->m_rotationDelta);
            this->m_lastPosition = eng->m_p1Pos;
            return;
        }
        if (pl && !eng->m_midStep && eng->m_p2Split && this == pl->m_player2) {
            PlayerObject::updateRotation(eng->m_rotationDelta);
            this->m_lastPosition = eng->m_p2Pos;
            return;
        }

        PlayerObject::updateRotation(t);
    }

    // Ship rotation accumulates across the sub-steps and is applied once at
    // the end of the tick, so a split tick rotates the ship exactly as far as
    // an unsplit one would.
    void updateShipRotation(float t) {
        auto* eng = cbf::Engine::get();
        if (eng->m_shipRotHeld) {
            auto* pl = PlayLayer::get();
            if (pl && this == pl->m_player2)
                eng->m_shipRotAccumP2 += t;
            else
                eng->m_shipRotAccum += t;
            return;
        }

        PlayerObject::updateShipRotation(t);
    }

    // Diagnostic only. GD decides a slope launch here: when m_isOnSlope and
    // m_wasOnSlope differ and the player is now off the slope, it stamps
    // m_slopeEndTime and moves the slope velocity into y-velocity.
    void postCollision(float dt, bool betweenSteps) {
        auto* pl = PlayLayer::get();
        bool const p1 = pl && this == pl->m_player1;
        bool const edge = p1 && m_isOnSlope != m_wasOnSlope;
        if (p1)
            gucci::slopediag::g_postCalls++;
        if (edge) {
            auto* gb = GucciEngine::get();
            gucci::slopediag::log(fmt::format(
                "  {}-PC f={} in: is={} was={} dart={} between={} dt={:.4f} et={:.3f}",
                gb->analyzerOwnsRun() ? "CALC" : "PLAY", gb->updater.getFrame(),
                m_isOnSlope ? 1 : 0, m_wasOnSlope ? 1 : 0, m_isDart ? 1 : 0,
                betweenSteps ? 1 : 0, dt, m_slopeEndTime));
        }
        PlayerObject::postCollision(dt, betweenSteps);
        if (edge) {
            auto* gb = GucciEngine::get();
            gucci::slopediag::log(fmt::format(
                "  {}-PC f={} out: is={} was={} et={:.3f} ys={:.3f} sVel={:.3f} curS={}",
                gb->analyzerOwnsRun() ? "CALC" : "PLAY", gb->updater.getFrame(),
                m_isOnSlope ? 1 : 0, m_wasOnSlope ? 1 : 0, m_slopeEndTime,
                m_yVelocity, (double)m_slopeVelocity, m_currentSlope ? 1 : 0));
        }
    }

    // GD gives the player its plain width and height again as it turns into a
    // wave or a spider, or back. A portal does that in the middle of a
    // collision pass, and the rest of the pass counts on them. (An iPhone's GD
    // 2.2091 has no known address for these: there it's the next pass.)
#if !(defined(GEODE_IS_IOS) && GB_GEODE6)
    void toggleDartMode(bool enable, bool noEffects) {
        PlayerObject::toggleDartMode(enable, noEffects);
        playerbox::fit(this);
    }

    void toggleSpiderMode(bool enable, bool noEffects) {
        PlayerObject::toggleSpiderMode(enable, noEffects);
        playerbox::fit(this);
    }

    void resetPlayerIcon() {
        PlayerObject::resetPlayerIcon();
        playerbox::fit(this);
    }
#endif

    void playDeathEffect() {
        auto& upd = GucciEngine::get()->updater;
        if (upd.m_preventDeath || upd.m_predicting)
            return;
        PlayerObject::playDeathEffect();
    }

    void playSpawnEffect() {
        if (GucciEngine::get()->practiceFix.m_loadCheckpoint)
            return;
        if (::Bot::get()->frameWindow().hideSpawnEffects())
            return;
        PlayerObject::playSpawnEffect();
    }

    void spawnCircle() {
        if (::Bot::get()->frameWindow().hideSpawnEffects())
            return;
        PlayerObject::spawnCircle();
    }

    // Layout mode: your icon shows even while the level hides it (the hide
    // player and options triggers; GucciBot, 2026-12-22). A level hides it to
    // draw a character of its own over you, and in a layout that decoration is
    // gone: nothing showed where you are. It's only what's drawn: GD reads the
    // flag this sets for the icon, its trail and its particles. Player 2
    // outside a dual part is hidden another way (setVisible), so it stays gone.
    void toggleVisibility(bool visible) {
        if (!visible && GucciEngine::get()->inLayoutLevel())
            return;
        PlayerObject::toggleVisibility(visible);
    }

    // Macro Buffing's spider snaps (a caller from anticroom's source
    // drop): the trail buffer records where the spider dashed from and to,
    // which the per-tick trail skips. saveSpiderDash takes only the real
    // players, so a trajectory copy's dash isn't recorded. Absense hooks this
    // too, to hide its copies' effects.
    void playSpiderDashEffect(cocos2d::CCPoint p0, cocos2d::CCPoint p1) {
        ::Bot::get()->trailBuffer().saveSpiderDash(this, p0, p1);
        PlayerObject::playSpiderDashEffect(p0, p1);
    }

    void setYVelocity(double velocity, int type) {
        double const quantum = yVelocityQuantum();
        if (quantum >= kVanillaQuantum)
            return PlayerObject::setYVelocity(velocity, type);
        m_yVelocity = quantise(velocity, quantum);
    }

    // A fake player drawn for a trajectory preview must not count toward the
    // real attempt's jump tally.
    void incrementJumps() {
        if (TrajectoryPredictionService::get().ownsPreviewPlayer(this))
            return;
        // Nor a jump by a copy in Absense's look-ahead.
        if (auto& t = ::Bot::get()->trajectory(); t.drawing() || t.simulating())
            return;
        PlayerObject::incrementJumps();
    }

#ifndef GEODE_IS_IOS // inlined there: nothing to hook
    // Level flipping is a gameplay effect; in the editor it fights the
    // editor's own camera handling. On GD 2.2091 one of update's two calls
    // is inlined; the midhook above covers that one.
    bool levelFlipping() {
        if (LevelEditorLayer::get())
            return false;
        return PlayerObject::levelFlipping();
    }
#endif

    // Pending checkpoints are GD's own deferred-placement path. The practice
    // fix places and restores checkpoints itself, so letting GD drop one from
    // under it desyncs the two. Silicate suppresses this outright.
    // (An iPhone's GD 2.2091 has no known address for it; the hook only ever
    // called GD's own code on an iPhone, so nothing is lost without it.)
#if !(defined(GEODE_IS_IOS) && GB_GEODE6)
    void removePendingCheckpoint() {
#if GB_GD_CHECKPOINT_POLL
        // GucciBot (2026-12-24): where GD may run its own tryPlaceCheckpoint
        // (an iPhone), it also has to take back the one it made: at a respawn,
        // a gamemode change or a checkpoint placed by hand, a leftover one
        // would be stored later, from another attempt. Nothing to do where the
        // hook below sees every call: then there never is one.
        PlayerObject::removePendingCheckpoint();
#endif
    }
#endif

    // Replaces GD's placement with a timeout, so holding the key does not
    // spray checkpoints. 0.2s in quick mode, 1s otherwise, measured on the
    // game state's own clock rather than real time.
    void tryPlaceCheckpoint() {
        if (gucci::gdcheckpoints::bypassPlacing())  // test builds only
            return PlayerObject::tryPlaceCheckpoint();
        if (!GameManager::get()->getGameVariable("0027"))
            return;
        double const timeout = this->m_quickCheckpointMode ? 0.2 : 1.0;
        if ((this->m_gameLayer->m_gameState.m_totalTime - this->m_lastCheckpointTime) > timeout) {
            this->m_gameLayer->m_uiLayer->onCheck(nullptr);
            this->m_shouldTryPlacingCheckpoint = false;
            this->m_lastCheckpointTime = this->m_totalTime;
        }
    }

    void releaseAllButtons() {
        auto* gb = GucciEngine::get();
        // GucciBot (2026-12-21): a pause and its resume end the hold, as in
        // plain GD. Not here while recording, where GucciBot lets go itself so
        // the macro has the release too, nor in playback, where the macro's
        // hold goes on (hooks/pause_hold.hpp).
        bool const letGo = pausehold::g_inGdPause ? gb->isIdle()
                                                  : gb->updater.m_canDie || gb->isPlaying();
        if (letGo)
            PlayerObject::releaseAllButtons();
    }
};
