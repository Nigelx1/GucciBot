#include "hacks/safemode.hpp"
#include "core/mcp_only.hpp"

#include "core/GucciBot.hpp"
#include "core/bot_switch.hpp"
#include "absense/glue.hpp"
#include "analysis/pathfinder.hpp"
#include "hacks/autoclicker.hpp"
#include "hacks/hitborders.hpp"
#include "visual/counter.hpp"
#include "hacks/hud.hpp"
#include "hacks/player_box.hpp"
#include "legacy/game.hpp"
#include "hacks/run_rules.hpp"
#include "mcp/mcp_server.hpp"
#include "render/renderer.hpp"
#include "trainers/click_indicators.hpp"
#include "trainers/trainer_core.hpp"
#include "trainers/lane.hpp"
#include "trainers/videomode.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/EndLevelLayer.hpp>
#include <Geode/modify/GJGameLevel.hpp>
#include <Geode/modify/GameManager.hpp>
#include <Geode/modify/GameStatsManager.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/TextArea.hpp>
#include "core/geode_compat.hpp" // sha256
#include "hacks/safemode_2209.hpp" // GB_SAFETY_2209: GD 2.2091's half

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string_view>

using namespace geode::prelude;

namespace gucci::safemode {

    namespace {

        // The owner's password: the hex of 10,000 rounds of SHA-256 over
        // kSalt + the password. Empty: nothing unlocks.
        constexpr const char* kOwnerTarget = "4a9a35d0a6ff41536fd6169500a07d495a010d7ad87dc82e6c770b14afe52f98";
        constexpr const char* kSalt = "guccibot-unlock:";
        constexpr int kRounds = 10000;
        constexpr int kHalf = 5000;

        using Digest = std::array<uint8_t, 32>;

        Digest rounds(std::span<uint8_t const> seed, int n) {
            Digest h = geode::sha256(seed).data;
            for (int i = 1; i < n; ++i)
                h = geode::sha256(std::span<uint8_t const>(h.data(), h.size())).data;
            return h;
        }

        std::string hex(Digest const& d) {
            static constexpr char kDigits[] = "0123456789abcdef";
            std::string s;
            for (auto b : d) {
                s += kDigits[b >> 4];
                s += kDigits[b & 15];
            }
            return s;
        }

        bool unhex(std::string const& s, Digest& out) {
            if (s.size() != 64)
                return false;
            auto nib = [](char c) -> int {
                return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            };
            for (size_t i = 0; i < 32; ++i) {
                int hi = nib(s[2 * i]), lo = nib(s[2 * i + 1]);
                if (hi < 0 || lo < 0)
                    return false;
                out[i] = static_cast<uint8_t>(hi * 16 + lo);
            }
            return true;
        }

        // The 5,000-round midpoint is what an unlocked machine keeps; it only
        // counts if 5,000 more rounds reach the target.
        bool tokenOpens(Digest const& token) {
            return *kOwnerTarget && hex(rounds(std::span<uint8_t const>(token.data(), token.size()), kRounds - kHalf)) ==
                                        kOwnerTarget;
        }

        struct State {
            bool loaded = false;
            bool safe = true;
            bool hidden = false;
            bool green = false;
            bool unlocked = false;
        };

        State& st() {
            static State s;
            if (!s.loaded) {
                s.loaded = true;
                auto* mod = Mod::get();
                s.safe = mod->getSavedValue<bool>("safe_mode_auto", true);
                s.hidden = mod->getSavedValue<bool>("cheat_dot_hidden", false);
                s.green = mod->getSavedValue<bool>("cheat_dot_green", false);
                Digest token{};
                s.unlocked = unhex(mod->getSavedValue<std::string>("owner_unlock", ""), token) && tokenOpens(token);
            }
            return s;
        }

        // A cheat was on at some point in this attempt (reset with the level).
        bool g_tainted = false;

        // The reset under way goes back to a checkpoint, not to the start
        // (noteCheckpointRespawn): the same attempt.
        bool g_checkpointRespawn = false;

        // Forced by the gucci_force_safe_mode tool: until the game closes.
        bool g_forcedByTool = false;

        // A queue is running (setQueueHold).
        bool g_queueHold = false;

        // The environment the game was started with, read once.
        bool forcedByEnvironment() {
            static bool const s_on = [] {
                char const* value = std::getenv("GUCCIBOT_FORCE_SAFE_MODE");
                return value && *value && std::string_view(value) != "0";
            }();
            return s_on;
        }

    } // namespace

    bool forced() {
        return forcedByEnvironment() || g_forcedByTool;
    }

    void setQueueHold(bool on) {
        g_queueHold = on;
    }

    bool queueHold() {
        return g_queueHold;
    }

    bool testLaunch() {
        return forcedByEnvironment();
    }

    bool tainted() {
        return g_tainted;
    }

    void noteCheckpointRespawn() {
        g_checkpointRespawn = true;
    }

    void forceForSession() {
        if (forced())
            return;
        g_forcedByTool = true;
        mcp::mcpFileLog("[safe mode] forced on for this launch (gucci_force_safe_mode)");
    }

    bool autoSafeMode() {
        return st().safe;
    }

    void setAutoSafeMode(bool on) {
        st().safe = on;
        Mod::get()->setSavedValue("safe_mode_auto", on);
    }

    bool unlocked() {
        return st().unlocked;
    }

    bool unlock(std::string const& password) {
        std::string const seed = std::string(kSalt) + password;
        Digest const token =
            rounds(std::span<uint8_t const>(reinterpret_cast<uint8_t const*>(seed.data()), seed.size()), kHalf);
        if (!tokenOpens(token))
            return false;
        Mod::get()->setSavedValue<std::string>("owner_unlock", hex(token));
        st().unlocked = true;
        return true;
    }

    void lock() {
        Mod::get()->setSavedValue<std::string>("owner_unlock", "");
        st().unlocked = false;
        setDotHidden(false);
    }

    bool dotHidden() {
        return st().unlocked && st().hidden;
    }

    void setDotHidden(bool hidden) {
        if (hidden && !st().unlocked)
            return;
        st().hidden = hidden;
        Mod::get()->setSavedValue("cheat_dot_hidden", hidden);
    }

    bool greenDot() {
        return st().green;
    }

    void setGreenDot(bool on) {
        st().green = on;
        Mod::get()->setSavedValue("cheat_dot_green", on);
    }

    // Anything that shows the way through the level counts as a cheat too
    // (Nigel, 2026-10-19: it takes the memory out of memory levels): Click
    // Indicators, the Survival Indicator and its click cue, the path preview,
    // the macro's path, its clicks near you (Practice range), the trainers'
    // ghosts in their own levels -- the macro's, and your best attempt's --
    // their Video Mode and click bar there, and the AI pathfinder's level map,
    // planned route and next gate.
    bool showsTheWay() {
        auto* gb = GucciEngine::get();
        if (clickind::active() || gb->pathPreview)
            return true;
        // The Survival Indicator says, a tick at a time, whether a click now
        // lives: the path preview's question, asked for you (Nigel,
        // 2026-10-28). The cue only plays while it's on.
        if (gb->survivalIndicator)
            return true;
        if (gb->showMacroPath && !gb->replay.m_pathSamples.empty())
            return true;
        // Hitborders' possible positions: where the macro's timings can take
        // you, drawn ahead of you (NaN GD's idea; hacks/positions.hpp). Only
        // drawn with the borders shown, which is a cheat already; counted on
        // its own all the same. No file is read for this.
        if (HitborderOverlay::get()->settings.positions && HitborderOverlay::get()->settings.show)
            return true;
        if (gb->practiceRangeEnabled && !gb->replay.m_actionAtom.m_actions.empty())
            return true;
        using trainers::Kind;
        if (trainers::followsLevel(Kind::Jupiter) &&
            ((gb->jupiterGhostEnabled && !gb->jupiterMacro.pathSamples.empty()) || gb->jupiterBestGhostEnabled))
            return true;
        if (trainers::followsLevel(Kind::Any) &&
            ((gb->trainerGhostEnabled && !gb->trainerMacro.pathSamples.empty()) || gb->trainerBestGhostEnabled))
            return true;
        // Video Mode over its trainer's own level: someone's run, played over
        // yours on the level's own clock, the same as the ghosts (2026-11-02).
        auto const video = videomode::source();
        if ((video == videomode::Source::Jmf && trainers::followsLevel(Kind::Jupiter)) ||
            (video == videomode::Source::Trainer && trainers::followsLevel(Kind::Any)))
            return true;
        // A trainer page's click bar while it follows its own level: the
        // macro's next clicks, scrolling past with the level (Nigel,
        // 2026-11-02). It only follows while the page is drawn.
        for (Kind k : {Kind::Jupiter, Kind::Any}) {
            auto const s = trainers::state(k);
            if (s.pageVisible && s.barEnabled && !s.macro.clickIntervalsSec.empty() && trainers::followsLevel(k))
                return true;
            // ... and the trainer lane drawn over that level (2026-11-17).
            if (trainers::lane::shownInLevel(k))
                return true;
        }
        // The AI pathfinder's level map, drawn over a level: the gaps you fit
        // through, the parts that move and the choices ahead (2026-11-02).
        if (absense::levelMapShown() && PlayLayer::get())
            return true;
        // Its planned route through the level, and the way it found to the
        // route's next gate (Pathfinder page > Next gate), drawn over the level
        // until a new one replaces it (Nigel, 2026-11-02).
        if (auto* pl = PlayLayer::get()) {
            if (absense::routeShown())
                return true;
            if (pl->m_objectLayer && pl->m_objectLayer->getChildByID("route-leg"_spr))
                return true;
        }
        return false;
    }

    // Legit only (hacks/legit.cpp) holds off everything read here and in
    // showsTheWay: a new cheat here needs a row there too.
    bool cheatingNow() {
        auto* gb = GucciEngine::get();
        if (gb->standingDown || botswitch::takenOut())
            return false;
        auto const& u = gb->updater;
        return gb->isPlaying()                       // a macro playing
               // The pathfinders record as they play, so isPlaying() never saw
               // them: a pathfinder run on an online level could save a real
               // completion. Both count, and so does Calculate.
               || absense::isRunning() || gucci::Pathfinder::get()->active || gb->analyzerOwnsRun()
               || std::abs(u.m_tps - 240.0) > 1e-6     // physics at another rate
               || std::abs(u.m_speedhack - 1.0) > 1e-6 // speedhack
               || gb->noclipEnabled || u.m_preventDeath
               || gb->forcedPlatformer // a level played as platformer that isn't one
               || showsTheWay()       // the way through shown in the level: no memory left to test
               || u.m_paused // frame advance
               || Autoclicker::get()->enabled || Autoclicker::get()->blackOrbDouble
               || legacy::on()        // the players move by older rules
               || playerbox::changed() // a player's hitbox, or the height it's held at
               // Seeing what a player can't (2026-11-02; the Demonlist's
               // allowed-mods sheet marks each one Not Allowed): hitboxes and
               // hitborders drawn while you play - their Show on death
               // switches stay allowed, as the sheet allows on-death hitboxes
               // - and no mirror effect while it applies.
               || gb->showHitboxes || HitborderOverlay::get()->settings.show
               // Visual difficulty marks spikes nobody can see.
               || visual::Counter::get().on()
               // Layout mode: the level it was opened with, until that level is
               // closed, not the switch. Its objects stay changed when the
               // switch goes off, and an attempt started after that counted as
               // clean (GucciBot, 2026-12-21). A level opened without it isn't
               // touched by switching it on.
               || (gb->layoutLevel && PlayLayer::get())
               || (gb->noMirrorEffect && (!gb->noMirrorRecordingOnly || gb->isRecording()))
               // Recording by itself (Nigel, 2026-11-02: the list bans "Record"
               // in every mod menu, and it runs on physics ticks). That also
               // covers the switches that only act while recording: RNG lock,
               // Mirror inputs and Maintain gravity.
               || gb->isRecording()
               // HUD readouts the sheet doesn't list: Touching orbs and Time
               // warp (Nigel, 2026-11-02).
               || hud::showsCheat(gb->hud)
#if GB_SAFETY_2209
               // GD 2.2091's own Ignore Damage, and GD's own speed off 1x
               // (Nigel, 2026-11-16; hacks/safemode_2209.cpp).
               || gdOwnCheat()
#endif
            ;
    }

    // GucciBot (2026-12-24): frame advance switched on and off without a step,
    // or the path preview or hitboxes looked at only in GD's pause menu, left
    // no mark, and the attempt counted. In the pause menu only what is drawn
    // there counts (hacks/run_rules.hpp).
    void markWithoutATick(bool inPauseMenu) {
        auto* gb = GucciEngine::get();
        if (gb->standingDown || botswitch::takenOut())
            return;
        bool const drawn = showsTheWay() || gb->showHitboxes || HitborderOverlay::get()->settings.show ||
                           visual::Counter::get().on() || hud::showsCheat(gb->hud);
        if (rules::marksWithoutATick(inPauseMenu, cheatingNow(), drawn))
            g_tainted = true;
    }

} // namespace gucci::safemode

using namespace gucci;

namespace {
    // A run safe mode keeps from counting: the Safe mode switch on (Hacks >
    // Gameplay - nothing counts, cheat or not), or auto safe mode on and a
    // cheat on at some point in this attempt (or right now).
    // GucciBot (2026-10-23): the switch did nothing until now. It set
    // protectedMode and nothing read it - a half-port since the -bz menu (the
    // old menu only saved it), and it wasn't saved either, so it was off again
    // at every launch. Silicate's SafeMode.cpp is the full version; the stats,
    // achievements and attempt counts it also keeps are at the end of this file.
    // A test run's forced safe mode (safemode.hpp) counts as the switch.
    bool heldAnyway() {
        return GucciEngine::get()->protectedMode ||
#if GB_SAFETY_2209
               // (Tests can let attempts count, in the game's memory only, to see
               // what GD keeps of them: testCounts in hacks/safemode_2209.cpp.)
               (safemode::forced() && !safemode::testCounts()) ||
#else
               safemode::forced() ||
#endif
               safemode::queueHold();
    }

    bool shielded() {
        return safemode::rules::runHeld(heldAnyway(), safemode::autoSafeMode(), safemode::g_tainted,
                                        safemode::cheatingNow());
    }

    // GucciBot (2026-12-24): for the attempt counts, which GD raises for the new
    // attempt inside its reset. shielded() still goes by the old one's mark
    // there, so the first clean attempt after a cheated one wasn't counted.
    bool newAttemptShielded() {
        return safemode::rules::newAttemptHeld(heldAnyway(), safemode::autoSafeMode(),
                                               safemode::g_checkpointRespawn, safemode::g_tainted,
                                               safemode::cheatingNow());
    }

    // A cheat dot (in the level or on the end screen) that isn't drawn while a
    // render runs (Nigel, 2026-11-09: "remove the cheat indicator for all
    // renders cus theres no way to get raw footage"). Checked as the node is
    // drawn, so no frame the renderer captures has it, whenever the render
    // starts or stops; outside a render it draws as before.
    class CheatDotNode : public CCDrawNode {
    public:
        static CheatDotNode* create() {
            auto* node = new CheatDotNode();
            if (node->init()) {
                node->autorelease();
                return node;
            }
            delete node;
            return nullptr;
        }

        void visit() override {
            if (gucci::SLRenderer::get()->isRecording())
                return;
            CCDrawNode::visit();
        }
    };

    // Whether the last completion was shielded, as it was when levelComplete
    // ran (and the layer it ran on). The end screen comes after the completion
    // animation, and a cheat or the Safe mode switch can change in between:
    // its "Level Verified!" line follows what levelComplete did, not what
    // shielded() says by then.
    PlayLayer* g_completeLayer = nullptr;
    bool g_completeShielded = false;
    // GucciBot (2026-11-19, Nigel): with safe mode off, a run with a cheat or
    // the bot on verifies an editor level again, as before 2026-11-10. He
    // verifies editor copies with the bot to move their percentages from
    // 2.1's x-position ones to 2.2's frame-based ones. Safe mode on still
    // never verifies (shielded() below), and the end screen says so.
} // namespace

bool gucci::safemode::runHeldNow() {
    return shielded();
}

// GD's own test-mode flag is never left changed. GD sets it for a start position
// (a startpos switch resets around it), and the first version, which overrode it
// every frame, let a startpos run save its death % and crashed a startpos switch
// (dihmaster, 2026-10-12). Instead, as QOLMod's safe mode does it: the flag is
// raised only while levelComplete runs, the new-best popup is skipped, and
// GJGameLevel::savePercentage (where a death's % is saved) is skipped.
class $modify(GB7SafeModePlayLayer, PlayLayer) {
    static void onModify(auto& self) {
        // GucciBot (2026-12-22): safe mode's reset goes around GucciBot's own
        // (GB7PlayLayer, hooks/hook_playlayer.cpp: one number after this).
        // That one ends the old attempt's cheats after GD's reset: it puts a
        // macro's own TPS back and stops the pathfinder. The new attempt's
        // mark, resetLevel below, is taken once all of that is done. Taken
        // inside it, a clean attempt started out marked as cheated. The order
        // was right before only by which file came first.
        (void)self.setHookPriorityPre("PlayLayer::resetLevel", Priority::First - 2);
        gucci::mcponly::keep(self);  // stays in an MCP-only test launch (core/mcp_only.hpp)
    }

    struct Fields {
        CCDrawNode* red = nullptr;
        CCDrawNode* green = nullptr;
    };

    bool init(GB_PLAYLAYER_INIT_PARAMS) {
        safemode::g_tainted = false;
        if (!PlayLayer::init(GB_PLAYLAYER_INIT_ARGS))
            return false;
        // The dots: top left, on the PlayLayer itself rather than its UI layer
        // (which some mods hide), so recordings show them (renders don't:
        // CheatDotNode). Red while
        // a cheat is on with auto safe mode off; green, if wanted, while none is.
        auto const win = CCDirector::get()->getWinSize();
        auto make = [&](ccColor4F color, const char* id) {
            auto* dot = CheatDotNode::create();
            dot->drawDot(ccp(9.f, win.height - 9.f), 4.5f, color);
            dot->setVisible(false);
            dot->setID(id);
            this->addChild(dot, 1000);
            return dot;
        };
        m_fields->red = make(ccc4f(1.f, 0.16f, 0.16f, 1.f), "cheat-dot"_spr);
        m_fields->green = make(ccc4f(0.2f, 0.85f, 0.35f, 1.f), "clean-dot"_spr);
        // A test run's forced safe mode says so where someone plays: no dot
        // shows it (the red one is hidden while forced), and a game a test
        // left open may be the owner's next session. Next frame, once the
        // level is up.
        if (safemode::forced())
            Loader::get()->queueInMainThread([] {
                Notification::create("Safe mode is on for this launch: runs here don't count.",
                                     NotificationIcon::Info, 4.f)
                    ->show();
            });
        return true;
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        // A respawn at a checkpoint (practice or platformer, or a step back)
        // carries on the same attempt: what was cheated before it still
        // counts, so it only adds to the taint. Only a reset to the start
        // is a new attempt that starts clean. Before (2026-11-17), every
        // reset set it to what was on right now: record to a platformer
        // checkpoint with intentional death armed, stop recording, die, and
        // the run from the checkpoint counted as legit.
        //
        // Every respawn that resumes at a checkpoint sets the flag: GD's
        // resetLevel only resumes from the last entry in m_checkpointArray
        // (or a start position's own saved state, which is a start), and
        // with GucciBot on that array gets an entry only in the branches of
        // handleResetWithCheckpoints that return true (GucciBot's
        // storeCheckpoint never hands GD one). That includes the plain-play
        // platformer branch (a death after a platformer checkpoint respawns
        // there, 2026-11-17-j), so the mark holds through it. Checked in GD
        // 2.2091's code (resetLevel 0x5192bb..0x5193e2, storeCheckpoint
        // 0x516510); the 2.2081 lane read the same in 2.2081's.
        bool const sameAttempt = safemode::g_checkpointRespawn;
        safemode::g_checkpointRespawn = false;
        if (sameAttempt)
            safemode::g_tainted = safemode::g_tainted || safemode::cheatingNow();
        else
            safemode::g_tainted = safemode::cheatingNow(); // a new attempt
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        bool const now = safemode::cheatingNow();
        if (now)
            safemode::g_tainted = true;
        bool const cheated = now || safemode::g_tainted; // this attempt
        // (Red: a cheat with nothing keeping the run from counting.)
        if (auto* red = m_fields->red)
            red->setVisible(cheated && !safemode::autoSafeMode() && !GucciEngine::get()->protectedMode &&
                            !safemode::forced() && !safemode::queueHold() && !safemode::dotHidden());
        if (auto* green = m_fields->green)
            green->setVisible(!cheated && safemode::greenDot());
    }

    void levelComplete() {
        bool const was = m_isTestMode;
        bool const shield = shielded();
        g_completeLayer = this;
        g_completeShielded = shield;
        if (shield)
            m_isTestMode = true; // only raised, and only for this call
#if GB_SAFETY_2209
        {
            // GD 2.2091: its no-progress flag too, so the death tracker's
            // writes and the playtime at a completion skip as well
            // (Silicate 1.1.2's NoProgress; hacks/safemode_2209.cpp).
            safemode::NoProgress speedFlag(this, shield, false);
            PlayLayer::levelComplete();
        }
#else
        PlayLayer::levelComplete();
#endif
        m_isTestMode = was;
    }

    void showNewBest(bool newReward, int orbs, int diamonds, bool demonKey, bool noRetry, bool noTitle) {
        if (shielded())
            return;
        PlayLayer::showNewBest(newReward, orbs, diamonds, demonKey, noRetry, noTitle);
    }
};

// The cheat mark on the end screen too, as Mega Hack keeps one there (the
// Demonlist requires it: "Cheat indicator on endscreen must remain enabled";
// Nigel, 2026-11-02). Red when a cheat was on at any point in the attempt,
// whatever safe mode did with the run, so a recording of the end screen
// shows it; green, if the green dot is on, when none was. Only the owner's
// unlocked "hide the red dot" hides it, and a render never shows it
// (CheatDotNode). Drawn in the panel's top-left corner, so it slides in with
// the panel.
// While GD writes a shielded editor completion's end-screen line (above).
static bool g_verifyLineSwap = false;
// The line it gets: safe mode's, or (2026-11-10) a cheat's with safe mode off.
static char const* g_verifyLineText = "";
// Whether the swap happened, for a warning in the log when it didn't (the line
// may be set another way on a platform it hasn't been tried on).
static bool g_verifyLineSwapped = false;

class $modify(GB7SafeModeVerifyText, TextArea) {
    static void onModify(auto& self) {
        gucci::mcponly::keep(self);  // stays in an MCP-only test launch (core/mcp_only.hpp)
    }

    void setString(gd::string text) {
        if (g_verifyLineSwap && std::string_view(text.c_str()).find("Verified!") != std::string_view::npos) {
            text = g_verifyLineText;
            g_verifyLineSwapped = true;
        }
        TextArea::setString(text);
    }
};

class $modify(GB7SafeModeEndLevel, EndLevelLayer) {
    static void onModify(auto& self) {
        gucci::mcponly::keep(self);  // stays in an MCP-only test launch (core/mcp_only.hpp)
    }

    void customSetup() {
        auto* gb = GucciEngine::get();
        // An editor level's end screen says "Level Verified!" from the level's
        // coins alone, but a shielded completion didn't verify it: levelComplete
        // ran with m_isTestMode raised, which skips GD's verify write (and the
        // level can't be uploaded). The line is swapped while GD writes it.
        // With safe mode off, a cheat or the bot verifies as GD does (see
        // g_completeShielded's note), so GD's own line stays.
        auto* pl = m_playLayer;
        bool const editor = !gb->standingDown && !botswitch::takenOut() && pl && pl->m_level &&
                            pl->m_level->m_levelType == GJLevelType::Editor;
        bool const wasShielded = editor && (pl == g_completeLayer ? g_completeShielded : shielded());
        g_verifyLineSwap = wasShielded;
        g_verifyLineText = "Safe mode was on: this run didn't verify the level.";
        g_verifyLineSwapped = false;
        bool const wantSwap = g_verifyLineSwap;
        EndLevelLayer::customSetup();
        g_verifyLineSwap = false;
        if (wantSwap && !g_verifyLineSwapped)
            log::warn("[SafeMode] the end screen's Level Verified line was not found to replace");
        if (gb->standingDown || botswitch::takenOut() || !m_mainLayer)
            return;
        bool const cheated = safemode::g_tainted || safemode::cheatingNow();
        bool const red = cheated && !safemode::dotHidden();
        bool const green = !cheated && safemode::greenDot();
        if (!red && !green)
            return;
        CCPoint at;
        if (m_listLayer) {
            auto const pos = m_listLayer->getPosition();
            auto const size = m_listLayer->getScaledContentSize();
            at = ccp(pos.x + 12.f, pos.y + size.height - 12.f);
        } else {
            auto const win = CCDirector::get()->getWinSize();
            at = ccp(14.f, win.height - 14.f);
        }
        auto* dot = CheatDotNode::create();
        dot->drawDot(at, 5.5f, red ? ccc4f(1.f, 0.16f, 0.16f, 1.f) : ccc4f(0.2f, 0.85f, 0.35f, 1.f));
        dot->setID(red ? "endscreen-cheat-dot"_spr : "endscreen-clean-dot"_spr);
        m_mainLayer->addChild(dot, 1000);
    }
};

class $modify(GB7SafeModeLevel, GJGameLevel) {
    static void onModify(auto& self) {
        gucci::mcponly::keep(self);  // stays in an MCP-only test launch (core/mcp_only.hpp)
    }

    void savePercentage(int percent, bool isPracticeMode, int clicks, int attempts, bool isChkValid) {
        if (PlayLayer::get() && shielded())
            return;
        GJGameLevel::savePercentage(percent, isPracticeMode, clicks, attempts, isChkValid);
    }
};

// GucciBot (2026-10-23): the rest of Silicate's safe mode (its
// src/hooks/SafeMode.cpp, by peony, GPL-3), under the same rule as the rest of
// this file: while a run is kept from counting, GD's stats aren't added to,
// achievements aren't reported, and the level's attempts and jumps and the
// session's attempt counts stay where they were. Hooked very late, as Silicate
// does, so only GD's own change is undone.
//
// Silicate's version is written for GD 2.2091. It also keeps the level's
// practice attempts and raises a "speed changed" flag around a death and a
// completion, both through raw offsets into 2.2091's classes. Neither is
// ported: 2.2081 has no practice attempt count (2.209 added it), and the
// offsets don't hold here; a death's percent and a completion are kept from
// counting above, the way QOLMod does it.
namespace {
    // Puts a value back as it was when the scope ends (Silicate's KeepValue).
    template <class T>
    class KeepValue {
    public:
        explicit KeepValue(T& value) : m_value(value), m_saved(value) {}
        ~KeepValue() {
            m_value = m_saved;
        }
        KeepValue(KeepValue const&) = delete;
        KeepValue& operator=(KeepValue const&) = delete;

    private:
        T& m_value;
        T m_saved;
    };
} // namespace

class $modify(GB7SafeModeCounts, PlayLayer) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("PlayLayer::resetLevel", Priority::VeryLate);
        gucci::mcponly::keep(self);  // stays in an MCP-only test launch (core/mcp_only.hpp)
        (void)self.setHookPriority("PlayLayer::updateAttempts", Priority::VeryLate);
    }

    // A new attempt: the level's attempt count. (Silicate keeps the session's
    // in updateAttempts, which a reset calls; both are kept in both here, in
    // case 2.2081 counts them in the other one.)
    void resetLevel() {
        if (!m_level || !newAttemptShielded())
            return PlayLayer::resetLevel();
        auto* gm = GameManager::get();
        KeepValue attempts(m_level->m_attempts);
        KeepValue session(gm->m_sessionAttempts);
        KeepValue session2(gm->m_sessionAttempts2);
        KeepValue normal(gm->m_sessionNormalAttempts);
        PlayLayer::resetLevel();
    }

    void updateAttempts() {
        if (!m_level || !newAttemptShielded())
            return PlayLayer::updateAttempts();
        auto* gm = GameManager::get();
        KeepValue attempts(m_level->m_attempts);
        KeepValue session(gm->m_sessionAttempts);
        KeepValue session2(gm->m_sessionAttempts2);
        KeepValue normal(gm->m_sessionNormalAttempts);
        PlayLayer::updateAttempts();
    }
};

class $modify(GB7SafeModeJumps, PlayerObject) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("PlayerObject::incrementJumps", Priority::VeryLate);
        gucci::mcponly::keep(self);  // stays in an MCP-only test launch (core/mcp_only.hpp)
    }

    void incrementJumps() {
        auto* pl = PlayLayer::get();
        if (!pl || !pl->m_level || !shielded())
            return PlayerObject::incrementJumps();
        KeepValue jumps(pl->m_level->m_jumps);
        PlayerObject::incrementJumps();
    }
};

// Every stat GD adds to in a level: jumps, attempts, orbs, stars and the rest.
class $modify(GB7SafeModeStats, GameStatsManager) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("GameStatsManager::incrementStat", Priority::VeryLate);
        gucci::mcponly::keep(self);  // stays in an MCP-only test launch (core/mcp_only.hpp)
    }

    void incrementStat(char const* key, int amount) {
        // "2" is the attempts, which a reset adds to for the attempt it starts.
        if (PlayLayer::get() && (key && std::string_view(key) == "2" ? newAttemptShielded() : shielded()))
            return;
        GameStatsManager::incrementStat(key, amount);
    }
};

// Silicate hooks AchievementManager::reportAchievementWithID, which has no
// Windows address in 2.2081's bindings; GameManager's has one on every
// platform.
class $modify(GB7SafeModeAchievements, GameManager) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("GameManager::reportAchievementWithID", Priority::VeryLate);
        gucci::mcponly::keep(self);  // stays in an MCP-only test launch (core/mcp_only.hpp)
    }

    void reportAchievementWithID(char const* key, int percent, bool dontNotify) {
        if (PlayLayer::get() && shielded())
            return;
        GameManager::reportAchievementWithID(key, percent, dontNotify);
    }
};

#if GB_SAFETY_2209
// For GD 2.2091's half (hacks/safemode_2209.cpp), which keeps its systems to
// the same rule as this file.
bool gucci::safemode::runShielded() {
    return shielded();
}

bool gucci::safemode::attemptShielded() {
    return newAttemptShielded();
}
#endif

// A launch the environment forces says so once, in Assistant Access's log, so
// a test run's log shows it was shielded from the first frame.
$on_mod(Loaded) {
    if (safemode::forced())
        mcp::mcpFileLog("[safe mode] forced on for this launch (GUCCIBOT_FORCE_SAFE_MODE is set)");
}
