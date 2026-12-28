// Autoclicker (see autoclicker.hpp).
//
// The rhythm is Silicate's (src/assist/autoclicker.cpp, by peony, GPL-3.0,
// the licence GucciBot is under too): press and stay down for holdTicks, let
// go and stay up for releaseTicks; clicksPerHold adds a release and a press
// more on the press tick, each; swift clicks let go on the press tick itself.
// What changed in the port: the clicker hands back what it would press
// (engine_updater.cpp queues it) instead of queueing buttons itself, it acts
// outside recording as well, it stands aside while something else owns the
// buttons, and a fresh start takes the game's own button state as its
// starting point, so the first thing it sends always changes something.
//
// The black orb UFO loop is Absent's, from Absense: see kBlackOrbLoop below.

#include "hacks/autoclicker.hpp"
#include "hacks/legit.hpp"

#include "absense/glue.hpp"
#include "analysis/pathfinder.hpp"
#include "core/GucciBot.hpp"

#include <Geode/Geode.hpp>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>

using namespace geode::prelude;

namespace gucci {

    namespace {

        using Settings = Autoclicker::PlayerSettings;

        // "Auto black orb UFO", ported 2026-10-03 from Absense's
        // src/assist/autoclicker.cpp (Absent, built on Silicate, GPL-3.0): the
        // black orb spam as Absent recorded it from a straight flight at
        // 720 TPS. A five tick loop, per tick:
        //
        //   1  tap, then push (hold starts)
        //   2  release, then tap
        //   3  tap, then push (hold starts)
        //   4  still held
        //   5  release, then tap
        //
        // then it starts over. No pause between cycles; the hold is one tick
        // long on odd cycles and two ticks long on even ones. The loop starts
        // from tick 1 whenever the clicker turns on and on every attempt.
        struct LoopTick {
            bool tapFirst;  // a tap (push + release) at the start of the tick
            bool push;      // a push that stays held at the end of the tick
            bool release;   // a release at the start of the tick (the hold ends)
            bool tapAfter;  // a tap after the release
        };

        constexpr LoopTick kBlackOrbLoop[] = {
            {true, true, false, false},    // 1: tap, push
            {false, false, true, true},    // 2: release, tap
            {true, true, false, false},    // 3: tap, push
            {false, false, false, false},  // 4: held
            {false, false, true, true},    // 5: release, tap
        };
        constexpr uint64_t kBlackOrbLoopTicks = std::size(kBlackOrbLoop);
        static_assert(kBlackOrbLoopTicks == 5, "the black orb UFO loop is five ticks long");

        bool twoPlayerLevel(PlayLayer* pl) {
            return pl && pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode;
        }

        // Whether the player holds that player's jump themselves, for "only
        // while holding". GD's UILayer keeps each button side's hold, from a
        // key, a mouse button or a touch, on every platform; the clicker's own
        // presses go straight to the game (engine_updater.cpp queues them) and
        // never reach it. Read as hook_playlayer.cpp reads it to put holds
        // back: by side, swapped where GD flips sides, and in a one-player
        // level either side is player 1's. The first version only heard
        // Space, W and Up, all as player 1's.
        bool humanHolds(PlayLayer* pl, bool player2) {
            auto* ui = pl ? pl->m_uiLayer : nullptr;
            if (!ui)
                return false;
            bool p1 = ui->m_p1Jumping || ui->m_p1TouchId != -1;
            bool p2 = ui->m_p2Jumping || ui->m_p2TouchId != -1;
            if (GucciEngine::get()->replay.hasFlippedControls() && !pl->m_isPlatformer)
                std::swap(p1, p2);
            if (!twoPlayerLevel(pl))
                p1 |= p2;
            return player2 ? p2 : p1;
        }

        // Whether the game has that player's jump button down right now.
        bool jumpDown(PlayLayer* pl, bool player2) {
            PlayerObject* p = pl ? (player2 ? pl->m_player2 : pl->m_player1) : nullptr;
            if (!p)
                return false;
            auto const it = p->m_holdingButtons.find(static_cast<int>(PlayerButton::Jump));
            return it != p->m_holdingButtons.end() && it->second;
        }

        // What has the buttons instead of the clicker right now, in words, or
        // nullptr. Calculate's legs and the pathfinders' runs only mean
        // something if nothing else touches the input, and a macro that plays
        // presses its own buttons.
        const char* buttonsOwner() {
            auto* gb = GucciEngine::get();
            if (gb->isPlaying())
                return "a macro is playing";
            if (gb->analyzerOwnsRun())
                return "Calculate is running";
            if (absense::isRunning() || absense::startPending() || Pathfinder::get()->active || gb->fwAnalyzing)
                return "the Pathfinder is running";
            return nullptr;
        }

        // A UFO on its way down (its own way down: gravity may be turned round)
        // that touches a black orb no click has taken yet.
        bool fallsOntoBlackOrb(PlayerObject* p) {
            if (!p || p->m_isDead || !p->m_isBird || !p->m_touchingRings)
                return false;
            if ((p->m_isUpsideDown ? -p->m_yVelocity : p->m_yVelocity) >= 0.0)
                return false;
            for (auto* ring : CCArrayExt<GameObject*>(p->m_touchingRings))
                if (ring && ring->m_objectType == GameObjectType::DropRing)
                    return true;
            return false;
        }

        // The saved values, per player: "autoclicker_p1_hold_ticks" and so on.
        struct SavedSwitch {
            const char* name;
            bool Settings::*field;
        };
        struct SavedCount {
            const char* name;
            int Settings::*field;
            int most;
        };
        constexpr SavedSwitch kPlayerSwitches[] = {
            {"enabled", &Settings::enabled},
            {"swift_clicks", &Settings::swiftClicks},
            {"black_orb_ufo", &Settings::blackOrbUfo},
        };
        constexpr SavedCount kPlayerCounts[] = {
            {"hold_ticks", &Settings::holdTicks, Autoclicker::kMaxTicks},
            {"release_ticks", &Settings::releaseTicks, Autoclicker::kMaxTicks},
            {"clicks_per_hold", &Settings::clicksPerHold, Autoclicker::kMaxClicksPerHold},
        };

        std::string savedKey(int player, const char* name) {
            return fmt::format("autoclicker_p{}_{}", player, name);
        }

    } // namespace

    Autoclicker::TickResult Autoclicker::processTick() {
        TickResult out;
        auto* pl = PlayLayer::get();
        if (!pl) {
            // Outside a level the clicker holds nothing (as in Silicate).
            reset();
            return out;
        }
        uint64_t const tick = GucciEngine::get()->updater.getFrame();
        bool const busy = buttonsOwner() != nullptr;
        runLane(0, p1, true, humanHolds(pl, false), busy, tick, out.p1);
        runLane(1, p2, twoPlayerLevel(pl), humanHolds(pl, true), busy, tick, out.p2);
        return out;
    }

    // `applies`: this player's input reaches this player (always for Player
    // 1; for Player 2 only in a two-player level, see the header).
    void Autoclicker::runLane(int index, PlayerSettings const& cfg, bool applies, bool userHolds, bool busy,
                              uint64_t tick, std::vector<bool>& events) {
        Lane& lane = m_lanes[index];

        // Hands off while something else owns the buttons; whatever the
        // clicker had down is theirs now. It starts over when they are done.
        if (busy) {
            lane = Lane{};
            return;
        }

        bool const on = enabled && cfg.enabled && applies && (!onlyWhileHolding || userHolds);
        if (!on) {
            // Switched off, or the player let go of jump: let go too, as
            // Silicate does on switching off, unless the game already has the
            // button up (the player's own release got there first).
            if (lane.down && applies && jumpDown(PlayLayer::get(), index == 1))
                events.push_back(false);
            lane = Lane{};
            return;
        }

        // The frame counter went back without a reset: start over.
        if (lane.lastTick != kNever && tick < lane.lastTick)
            lane = Lane{};
        // A fresh start begins from the button as the game has it: a press
        // when it is up, a release when it is down (held through a respawn,
        // or by the player's own press under "only while holding").
        if (lane.lastTick == kNever)
            lane.down = jumpDown(PlayLayer::get(), index == 1);

        if (cfg.blackOrbUfo)
            blackOrbTick(lane, tick, events);
        else
            rhythmTick(lane, cfg, tick, events);
    }

    void Autoclicker::rhythmTick(Lane& lane, PlayerSettings const& cfg, uint64_t tick, std::vector<bool>& events) {
        // A later switch to the black orb loop starts the loop from its top.
        lane.loopStart = kNever;

        // processTick also runs on ticks where the frame does not move (the
        // player is dead): one decision per tick.
        if (tick == lane.lastTick)
            return;
        if (lane.lastTick != kNever) {
            int const wait = std::max(1, lane.down ? cfg.holdTicks : cfg.releaseTicks);
            if (tick < lane.lastTick + static_cast<uint64_t>(wait))
                return;
        }
        lane.lastTick = tick;

        if (lane.down) {
            events.push_back(false);
            lane.down = false;
            return;
        }

        events.push_back(true);
        int const clicks = std::clamp(cfg.clicksPerHold, 1, kMaxClicksPerHold);
        for (int i = 1; i < clicks; ++i) {
            events.push_back(false);
            events.push_back(true);
        }
        lane.down = true;

        if (cfg.swiftClicks) {
            events.push_back(false);
            lane.down = false;
        }
    }

    // Absense's updateBlackOrbUfo, in the same order: the release, then the
    // tap (letting go first if the button is down), then the push.
    void Autoclicker::blackOrbTick(Lane& lane, uint64_t tick, std::vector<bool>& events) {
        if (tick == lane.lastTick)
            return;
        // First tick after (re)activation, or the tick went backwards (a step
        // back): the loop starts over from its first tick, button up.
        if (lane.loopStart == kNever || tick < lane.loopStart) {
            lane.loopStart = tick;
            if (lane.down) {
                events.push_back(false);
                lane.down = false;
            }
        }
        lane.lastTick = tick;

        LoopTick const& t = kBlackOrbLoop[(tick - lane.loopStart) % kBlackOrbLoopTicks];
        if (t.release && lane.down) {
            events.push_back(false);
            lane.down = false;
        }
        if (t.tapFirst || t.tapAfter) {
            if (lane.down) {
                events.push_back(false);
                lane.down = false;
            }
            events.push_back(true);
            events.push_back(false);
        }
        if (t.push) {
            events.push_back(true);
            lane.down = true;
        }
    }

    bool Autoclicker::doublesOnBlackOrb(GJBaseGameLayer* layer, bool side2) const {
        auto* pl = PlayLayer::get();
        auto* gb = GucciEngine::get();
        if (!blackOrbDouble || !gb->enabled || !pl || layer != pl || buttonsOwner())
            return false;
        bool const twoPlayer = twoPlayerLevel(pl);
        bool const player2 = twoPlayer && gb->replay.sideMovesPlayer2(pl, side2);
        // That player's black orb loop does its own double clicks, on its own ticks.
        if (Settings const& loop = player2 ? p2 : p1; enabled && loop.enabled && loop.blackOrbUfo)
            return false;
        if (twoPlayer)
            return fallsOntoBlackOrb(player2 ? pl->m_player2 : pl->m_player1);
        // One player: a click moves both icons of a dual.
        return fallsOntoBlackOrb(pl->m_player1) || (pl->m_gameState.m_isDualMode && fallsOntoBlackOrb(pl->m_player2));
    }

    void Autoclicker::reset() {
        m_lanes[0] = Lane{};
        m_lanes[1] = Lane{};
    }

    void Autoclicker::syncP2FromP1() {
        // Everything, the on/off included, as Silicate's copy does.
        p2 = p1;
    }

    bool Autoclicker::isClicking(bool player2) const {
        return m_lanes[player2 ? 1 : 0].down;
    }

    const char* Autoclicker::waitingFor() const {
        if (!enabled)
            return nullptr;
        auto* pl = PlayLayer::get();
        if (!pl)
            return "no level is open";
        if (const char* owner = buttonsOwner())
            return owner;
        if (!GucciEngine::get()->enabled)
            return "GucciBot is standing down";

        bool const twoPlayer = twoPlayerLevel(pl);
        bool const p2Clicks = twoPlayer && p2.enabled;
        if (!p1.enabled && !p2Clicks)
            return twoPlayer ? "both players are switched off" : "Player 1 is switched off";

        if (onlyWhileHolding) {
            bool const p1Held = p1.enabled && humanHolds(pl, false);
            bool const p2Held = p2Clicks && humanHolds(pl, true);
            if (!p1Held && !p2Held)
                return "jump is not held";
        }
        return nullptr;
    }

    void Autoclicker::loadSettings() {
        auto* mod = Mod::get();
        enabled = mod->getSavedValue<bool>("autoclicker_enabled", enabled);
        onlyWhileHolding = mod->getSavedValue<bool>("autoclicker_only_while_holding", onlyWhileHolding);
        blackOrbDouble = mod->getSavedValue<bool>("autoclicker_black_orb_double", blackOrbDouble);
        PlayerSettings* players[] = {&p1, &p2};
        for (int i = 0; i < 2; ++i) {
            PlayerSettings& s = *players[i];
            for (auto const& sw : kPlayerSwitches)
                s.*sw.field = mod->getSavedValue<bool>(savedKey(i + 1, sw.name), s.*sw.field);
            for (auto const& count : kPlayerCounts) {
                int64_t const v = mod->getSavedValue<int64_t>(savedKey(i + 1, count.name), s.*count.field);
                s.*count.field = static_cast<int>(std::clamp<int64_t>(v, 1, count.most));
            }
        }
    }

    void Autoclicker::saveSettings() const {
        auto* mod = Mod::get();
        mod->setSavedValue<bool>("autoclicker_enabled", legit::kept(enabled));  // never Legit only's forced off
        mod->setSavedValue<bool>("autoclicker_only_while_holding", onlyWhileHolding);
        mod->setSavedValue<bool>("autoclicker_black_orb_double", legit::kept(blackOrbDouble));
        PlayerSettings const* players[] = {&p1, &p2};
        for (int i = 0; i < 2; ++i) {
            for (auto const& sw : kPlayerSwitches)
                mod->setSavedValue<bool>(savedKey(i + 1, sw.name), players[i]->*sw.field);
            for (auto const& count : kPlayerCounts)
                mod->setSavedValue<int64_t>(savedKey(i + 1, count.name), players[i]->*count.field);
        }
    }

} // namespace gucci

$on_mod(Loaded) {
    gucci::Autoclicker::get()->loadSettings();
}
