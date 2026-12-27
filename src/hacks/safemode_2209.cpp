// See safemode_2209.hpp. GucciBot (2026-11-16, safety2209 lane): safe mode's
// half for GD 2.2091's new systems. The raw fields' numbers are Windows' in
// core/gd_addresses.hpp (Lane B; the offsets in the comments here are those)
// and macOS' and Android's in core/gd_safety_sites.hpp (2026-12-22).
//
// Ported in part from Silicate 1.1.2 (peony and contributors, GPL-3; its GD
// 2.2091 port, src/hooks/SafeMode.cpp and src/hooks/TimeSpeedControl.cpp):
// the NoProgress guard around a death, the AchievementManager hook, GD's speed
// held at 1x in applyTimeWarp, the speed slider and keys driving the bot's
// speed. The rest (playtime through pause and quit, the death-data writers,
// the upload, platformer saves, leaderboard times, Ignore Damage) is
// GucciBot's own, from a read of the 2.2091 executable (safety2209 lane notes).
//
// On Windows the hidden tests cover it. On macOS and Android nothing here has
// run in a game yet.

#include "hacks/safemode_2209.hpp"

#if GB_SAFETY_2209

#include "core/GucciBot.hpp"
#include "core/bot_switch.hpp"
#include "core/gd_addresses.hpp"
#include "core/gd_safety_sites.hpp"
#include "core/mcp_only.hpp"
#include "core/gd_version.hpp"
#include "hacks/safemode.hpp"
#include "hacks/safety_report.hpp"
#include "hooks/util_midhook.hpp"
#include "mcp/mcp_server.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/AchievementManager.hpp>
#include <Geode/binding/CheckpointGameObject.hpp>
#include <Geode/binding/CheckpointObject.hpp>
#include <Geode/binding/GJAccountManager.hpp>
#include <Geode/binding/GameLevelManager.hpp>
#include <Geode/binding/GameStatsManager.hpp>
#include <Geode/binding/PauseLayer.hpp>
#include <Geode/binding/UILayer.hpp>
#include <Geode/binding/Slider.hpp>
#include <Geode/binding/SliderThumb.hpp>
#include <Geode/binding/SliderTouchLogic.hpp>
#include <Geode/modify/AchievementManager.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/GJGameLevel.hpp>
#include <Geode/modify/GameLevelManager.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/TimeSpeedControl.hpp>
#include <Geode/modify/UILayer.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace geode::prelude;
using gucci::GucciEngine;
namespace v2091 = gucci::gdaddr::v2091;

// The Mac's bindings have no address for PlayLayer::dtBumpCell and
// GJGameLevel::dtBumpBucket, so those two are hooked by address there. (On
// iPhone nothing hooks them: GB_FEWER_GUARDS, safemode_2209.hpp.)
#if defined(GEODE_IS_MACOS)
#define GB_DT_BY_ADDRESS 1
#else
#define GB_DT_BY_ADDRESS 0
#endif
#define GB_DT_BY_NAME (!GB_DT_BY_ADDRESS && !GB_FEWER_GUARDS)

#if defined(GEODE_IS_WINDOWS)
// The named fields this file leans on, at the offsets GD's own code uses for
// them in the 2.2091 executable (levelComplete's test-mode gate reads
// +0x3328 before every progress write; the level at +0x878 and the players at
// +0xdb8 / +0xdc0 in resetLevel and dtCommitPlaytime). A bindings change that
// moved one fails the build here instead of reading the wrong memory.
// (core/gd_safety_sites.hpp does the same for macOS and Android.)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
static_assert(offsetof(GJBaseGameLayer, m_isTestMode) == 0x3328, "GJBaseGameLayer::m_isTestMode moved");
static_assert(offsetof(GJBaseGameLayer, m_level) == 0x878, "GJBaseGameLayer::m_level moved");
static_assert(offsetof(GJBaseGameLayer, m_player1) == 0xdb8, "GJBaseGameLayer::m_player1 moved");
static_assert(offsetof(GJBaseGameLayer, m_player2) == 0xdc0, "GJBaseGameLayer::m_player2 moved");
// What KeepRecords (below) puts back: dtCommitPlaytime adds to the first two
// (0x51e94c, 0x51e952), and the upload asks the third (0x2268f0).
static_assert(offsetof(GJGameLevel, m_sessionPlayTime) == 0x740, "GJGameLevel::m_sessionPlayTime moved");
static_assert(offsetof(GJGameLevel, m_totalPlayTime) == 0x744, "GJGameLevel::m_totalPlayTime moved");
static_assert(offsetof(GJGameLevel, m_deathDataPendingUpload) == 0x7b8, "GJGameLevel::m_deathDataPendingUpload moved");
#pragma clang diagnostic pop
#endif

namespace {

    // ---- the byte checks: each raw field is used only once GD's code that
    // reads it is found where it should be (core/gd_addresses.hpp).
    //
    // GucciBot (2026-12-22): a check can also be "not known yet": the numbers
    // for it haven't been read from that platform's GD file, so there is
    // nothing to look for (core/gd_safety_sites.hpp). What needs it stays off,
    // as with a failed one, and the guards below do their work another way. A
    // failed one says more: GD's code isn't what GucciBot knows, so every run
    // counts as a cheat (gdOwnCheat below).
    struct Check {
        enum State { NotKnown, Failed, Passed } state = NotKnown;

        explicit operator bool() const {
            return state == Passed;
        }
    };

    char const* text(Check c) {
        return c ? "true" : c.state == Check::Failed ? "false" : "not known yet";
    }

    // The worst of several.
    Check worst(std::initializer_list<Check> checks) {
        Check all{Check::Passed};
        for (Check c : checks) {
            if (c.state == Check::Failed)
                return c;
            if (!c)
                all = c;
        }
        return all;
    }

    Check look(char const* name, uintptr_t offset, std::initializer_list<uint8_t> const& expect) {
        if (expect.size() == 0)
            return {};
        auto const* at = reinterpret_cast<void const*>(geode::base::get() + offset);
        if (std::memcmp(at, expect.begin(), expect.size()) == 0)
            return {Check::Passed};
        log::error("[safety 2.2091] '{}': GD's code at {:#x} isn't what it should be (another GD version, or "
                   "the address is wrong); what needs it stays off",
                   name, offset);
        return {Check::Failed};
    }

    Check look(gucci::gdaddr::GuardedSite const& s) {
        return look(s.name, s.offset, s.expect);
    }

#if !defined(GEODE_IS_WINDOWS)
    // Every place of it (core/gd_safety_sites.hpp).
    Check look(gucci::gdaddr::GuardedCheck const& c) {
        Check all = look(c.name, c.places[0].offset, c.places[0].expect);
        for (auto const& place : c.places) {
            if (all && place.expect.size() != 0)
                all = look(c.name, place.offset, place.expect);
        }
        return all;
    }
#endif

    bool siteHolds(gucci::gdaddr::GuardedSite const& s) {
        return static_cast<bool>(look(s));
    }

    struct Checks {
        Check flags;             // PlayLayer +0x39f9 / +0x39fa
        Check speed;             // GJBaseGameLayer +0x3560 and +0x3564
        Check ignoreOff;         // the fields resetLevel clears to turn Ignore Damage off
        Check saveCheckpoint;    // PlayLayer +0x39f0, the platformer save's checkpoint
        Check practiceAttempts;  // GJGameLevel +0x6ac

        // Every one of them.
        Check every() const {
            return worst({flags, speed, ignoreOff, saveCheckpoint, practiceAttempts});
        }
    };

    // A test launch's stand-in for all of them (safety2209_probe "checks:"):
    // what the Mac and Android do before their GD files are read, or what any
    // GD does that isn't the one GucciBot knows, on a PC where all of them pass.
    std::optional<Check::State> g_testChecks;

    // What was really found, whatever a test wants the guards to believe.
    Checks const& realChecks() {
        static Checks const c = [] {
            Checks c;
            c.flags = look(v2091::kCheckFlags);
            c.speed = worst({look(v2091::kCheckSpeed), look(v2091::kCheckMusicSpeed)});
            c.ignoreOff = worst({c.flags, look(v2091::kCheckIgnoreDamageOff)});
            c.saveCheckpoint = look(v2091::kCheckSaveCheckpoint);
            c.practiceAttempts = look(v2091::kCheckPracticeAttempts);
            log::info("[safety 2.2091] byte checks: flags {}, speed {}, Ignore Damage {}, platformer save "
                      "checkpoint {}, practice attempts {}",
                      text(c.flags), text(c.speed), text(c.ignoreOff), text(c.saveCheckpoint),
                      text(c.practiceAttempts));
            if (c.every().state == Check::Failed)
                log::warn("[safety 2.2091] a byte check failed: every run counts as a cheat");
            else if (!c.every())
                log::info("[safety 2.2091] GD's file for this platform hasn't been read yet: a run with the bot or a "
                          "cheat on is kept from counting without it");
            return c;
        }();
        return c;
    }

    Checks const& checks() {
        if (!g_testChecks)
            return realChecks();
        static Checks s;
        Check const c{*g_testChecks};
        s = {c, c, c, c, c};
        return s;
    }

    // ---- which hooks are in, for Settings > Diagnostics (safetyReport below)

    struct GuardHook {
        std::string name;  // "PlayLayer::destroyPlayer"
        Hook* hook = nullptr;
    };

    std::vector<GuardHook>& guardHooks() {
        static std::vector<GuardHook> s;  // filled during static initialization, in any order
        return s;
    }

    void addGuard(std::string name, Hook* hook) {
        gucci::mcponly::keepHook(hook);  // stays in an MCP-only test launch (core/mcp_only.hpp)
        guardHooks().push_back({std::move(name), hook});
    }

    // From a $modify class's onModify: every hook of that class.
    template <class Self>
    void addGuards(Self& self) {
        for (auto& [name, hook] : self.m_hooks)
            addGuard(std::string(name), hook.get());
    }

    bool hookIn(std::string_view name) {
        bool found = false;
        for (auto const& g : guardHooks()) {
            if (g.name != name)
                continue;
            if (!g.hook || !g.hook->isEnabled())
                return false;
            found = true;
        }
        return found;
    }

    template <class T>
    T& field(void* base, uintptr_t offset) {
        return *reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(base) + offset);
    }

    // A function the bindings can't hook, hooked by address: only where its
    // first bytes are what they should be. A call to the hooked address from
    // inside the hook goes on to GD's own (Geode's manual hooks).
    template <class Fn>
    [[maybe_unused]] Hook* hookAt(gucci::gdaddr::GuardedSite const& s, Fn* detour) {
        if (!siteHolds(s))
            return nullptr;
#if defined(GEODE_IS_WINDOWS)
        constexpr auto convention = tulip::hook::TulipConvention::Thiscall;
#else
        constexpr auto convention = tulip::hook::TulipConvention::Default;
#endif
        auto res = Mod::get()->hook(reinterpret_cast<void*>(geode::base::get() + s.offset), detour, s.name, convention);
        if (res.isErr()) {
            log::error("[safety 2.2091] couldn't hook {}: {}", s.name, res.unwrapErr());
            return nullptr;
        }
        addGuard(s.name, res.unwrap());
        return res.unwrap();
    }

    // GucciBot is in charge (not standing down for another bot, not switched
    // off with Disable bot): Silicate's Bot::isEnabled().
    bool live() {
        auto* gb = GucciEngine::get();
        return !gb->standingDown && !gucci::botswitch::takenOut();
    }

    // What each guard did this launch (safety2209_probe).
    struct Counts {
        int deathsShielded = 0;
        int deathsTooEarly = 0;  // of those, the ones BeforeGdRecords kept out
        int playtimeShielded = 0;
        int deathWritesBlocked = 0;
        int uploadCalls = 0;
        int uploadsBlocked = 0;
        int uploadsPassed = 0;
        int scoresBlocked = 0;
        int achievementsBlocked = 0;
        int platformerSavesBlocked = 0;
        int platformerSavesPassed = 0;
        int platformerLoadsRefused = 0;
        int journalBlocked = 0;
        int journalPassed = 0;
        int speedPinned = 0;
    } g_counts;

    // A test launch's control run (safety2209_probe "noflag_on"): NoProgress
    // leaves GD's no-progress flag alone, so a test can see what GD would have
    // written without it (the writers' own holds below still apply).
    bool g_testNoFlag = false;

    // A test launch's attempts that count (safety2209_probe "counts_on"). Its
    // forced safe mode holds every attempt, so without this no test can see
    // what GD keeps of a clean one. It lives in the game's memory only: a test
    // launch writes none of GD's saves (hooks/test_save_guard.cpp), the
    // death-data upload stays held (holdUpload below asks forced() itself), no
    // achievement is reported (it would go to Steam), and it is refused in a
    // copy that's signed in to a GD account.
    bool g_testCounts = false;

    // The level being played, or the last one that was: GD's records of it as
    // they were at its first tick and as they are now (safetyReport). Numbers
    // only, so nothing of the level is held on to.
    struct Visit {
        bool seen = false;
        bool open = false;
        bool counted = false;  // a run that counts was played: the records are meant to move
        int id = 0;
        GJLevelType type = GJLevelType::Main;
        gucci::safereport::Prints start, now;
    } g_visit;

    // The player asked for them this launch (watchRecords below).
    bool g_recordsAsked = false;

    // May GD's records of a level be read for that block? They are texts
    // inside GD's classes: with a class laid out another way than Geode's
    // bindings say, reading one can crash the game. So while the byte checks
    // aren't passed (macOS and Android before their GD files are read), a
    // level start never does it by itself, only once the player has pressed
    // the block's button for it (GucciBot, 2026-12-24). Having the block on the
    // screen isn't enough: whoever opens Settings has it drawn.
    bool mayReadRecords() {
        return g_recordsAsked || checks().every();
    }

    gucci::safereport::Prints recordsOf(GJGameLevel* l) {
        using gucci::safereport::fingerprint;
        gucci::safereport::Prints p;
        p.deaths = fingerprint(fmt::format(
            "{}|{}|{}|{}|{}|{}|{}", std::string(l->m_deathsPerPercent), std::string(l->m_startPosDeathCounts),
            std::string(l->m_currentSessionAttempts), std::string(l->m_startPosAttemptHistory),
            std::string(l->m_deathMarkers), std::string(l->m_sessionLog), std::string(l->m_compressedSessionLog)));
        p.playtime = fingerprint(fmt::format("{}|{}", l->m_sessionPlayTime, l->m_totalPlayTime));
        std::string progress = fmt::format(
            "{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}", l->m_attempts.value(), l->m_jumps.value(), l->m_normalPercent.value(),
            l->m_practicePercent, l->m_practiceAttempts, l->m_orbCompletion.value(), l->m_newNormalPercent2.value(),
            l->m_attemptTime.value(), l->m_bestTime, std::string(l->m_inputsTime), std::string(l->m_platformerSaveReplay));
        auto* gsm = GameStatsManager::sharedState();
        for (int k = 1; k <= 40; ++k)
            progress += fmt::format("|{}", gsm->getStat(std::to_string(k).c_str()));
        progress += fmt::format("|{}", gsm->m_completedLevels ? gsm->m_completedLevels->count() : 0u);
        auto* am = AchievementManager::sharedState();
        progress += fmt::format("|{}", am->m_reportedAchievements ? am->m_reportedAchievements->count() : 0u);
        p.progress = fingerprint(progress);
        return p;
    }

    // A few lines in the log, not one per frame.
    void note(char const* what) {
        static int s_lines = 0;
        if (s_lines < 40) {
            ++s_lines;
            log::info("[safety 2.2091] {}", what);
        }
    }

}  // namespace

namespace gucci::safemode {

    NoProgress::NoProgress(PlayLayer* pl, bool on, bool testMode) {
        if (!on || !pl || (g_testNoFlag && testLaunch()))
            return;
        m_pl = pl;
        if (checks().flags) {
            m_raisedSpeed = true;
            m_wasSpeed = field<bool>(pl, v2091::kPlSpeedChanged);
            field<bool>(pl, v2091::kPlSpeedChanged) = true;
        }
        if (testMode) {
            m_raisedTest = true;
            m_wasTest = pl->m_isTestMode;
            pl->m_isTestMode = true;
        }
    }

    NoProgress::~NoProgress() {
        if (m_raisedSpeed)
            field<bool>(m_pl, v2091::kPlSpeedChanged) = m_wasSpeed;
        if (m_raisedTest)
            m_pl->m_isTestMode = m_wasTest;
    }

    // GD's Ignore Damage setting, a game variable (the pause menu's side
    // button and the keybind toggle it; PlayLayer::init applies it when an
    // editor level starts).
    constexpr char const* kIgnoreDamageVar = "0173";

    bool gdIgnoreDamageOn() {
        auto* pl = PlayLayer::get();
        if (!pl)
            return false;
        // Without the fields' byte check, GD's setting says it (GucciBot,
        // 2026-12-22). GD has Ignore Damage only in levels from the editor (its
        // keybind and its pause button both ask for the level's type first,
        // UILayer::handleAction 0x671c87 and PauseLayer::customSetup 0x4d7899),
        // and there it keeps the setting and the level's switch the same.
        if (!checks().ignoreOff)
            return pl->m_level && pl->m_level->m_levelType == GJLevelType::Editor &&
                   GameManager::get()->getGameVariable(kIgnoreDamageVar);
        // On right now: the layer's switch or a player's own flag (what GD's
        // keybind and pause button turn on and off), not the attempt's "used
        // Ignore Damage" mark, which stays until the next attempt.
        return field<bool>(pl, v2091::kGblIgnoreDamage) ||
               (pl->m_player1 && field<bool>(pl->m_player1, v2091::kPlayerIgnoreDamage)) ||
               (pl->m_player2 && field<bool>(pl->m_player2, v2091::kPlayerIgnoreDamage));
    }

    void gdIgnoreDamageOff() {
        auto* pl = PlayLayer::get();
        if (!pl)
            return;
        if (!checks().ignoreOff) {
            // GD's own keybind does all of what's below. It toggles, so only
            // while it's on (GucciBot, 2026-12-22).
            if (gdIgnoreDamageOn() && pl->m_uiLayer)
                pl->m_uiLayer->UILayer::handleAction(static_cast<int>(GJActionID::ToggleIgnoreDamage), true, 0.0);
            return;
        }
        // As GD's own keybind and pause button turn it off (UILayer::handleAction
        // 0x671ce7, PauseLayer::onSideButtonPressed 0x4d99d8): the layer's
        // switch and both players' flag, then the label. The attempt's "used
        // Ignore Damage" mark (+0x39f9) stays, as in GD, so this attempt still
        // doesn't count; GD's restart clears it. The setting goes off too, or
        // the next editor-level start turns Ignore Damage back on.
        field<bool>(pl, v2091::kGblIgnoreDamage) = false;
        if (pl->m_player1)
            field<bool>(pl->m_player1, v2091::kPlayerIgnoreDamage) = false;
        if (pl->m_player2)
            field<bool>(pl->m_player2, v2091::kPlayerIgnoreDamage) = false;
        if (auto* gm = GameManager::get(); gm && gm->getGameVariable(kIgnoreDamageVar))
            gm->setGameVariable(kIgnoreDamageVar, false);
        pl->updateTestModeLabel();
    }

    bool gdOwnCheat() {
        auto* pl = PlayLayer::get();
        if (!pl)
            return false;
        // A byte check that failed: GD isn't the one GucciBot knows, and a guard
        // that should be on is off. No run counts as clean (GucciBot,
        // 2026-12-22).
        if (checks().every().state == Check::Failed)
            return true;
        // One that isn't known yet is no reason to hold a run with nothing of
        // GucciBot's on (Nigel, 2026-12-22: safe mode on macOS and Android acts
        // on the attempts that used something, as on Windows). An attempt that
        // did is kept from counting without that check: the completion, the best
        // and the stats in safemode.cpp, the rest further down in this file.
        //
        // GD's Ignore Damage (Nigel, 2026-11-16: a cheat, like noclip). GD
        // itself keeps such an attempt from counting (+0x39f9), on every
        // platform.
        if (checks().flags ? field<bool>(pl, v2091::kPlIgnoreDamageUsed) : gdIgnoreDamageOn())
            return true;
        // GD's own speed (Nigel, 2026-11-16: any speed but 1x is a cheat).
        // While GucciBot is in charge it's held at 1x (applyTimeWarp, below)
        // and the slider moves GucciBot's speed, which safe mode reads
        // already; this catches the frames before it's put back. Without its
        // byte check it isn't read, and it can't be anything but 1x: a level
        // starts at 1x, and only GD's slider and its two speed keys change it
        // (every write to +0x3560 in GD's Windows code), which move GucciBot's
        // speed instead. GucciBot is only switched on or off with no level open.
        if (checks().speed && std::abs(field<float>(pl, v2091::kGblSpeed) - 1.f) > 1e-6f)
            return true;
        return false;
    }

    bool testCounts() {
        return g_testCounts && testLaunch();
    }

    std::string probeCounts() {
        auto const& c = g_counts;
        return fmt::format(
            "checks flags={} speed={} ignoreOff={} saveCheckpoint={}; deathsShielded={} playtimeShielded={} "
            "deathWritesBlocked={} uploadCalls={} uploadsBlocked={} uploadsPassed={} scoresBlocked={} "
            "achievementsBlocked={} platformerSavesBlocked={} platformerSavesPassed={} platformerLoadsRefused={} "
            "journalBlocked={} journalPassed={} speedPinned={} deathsTooEarly={}",
            text(checks().flags), text(checks().speed), text(checks().ignoreOff), text(checks().saveCheckpoint),
            c.deathsShielded,
            c.playtimeShielded, c.deathWritesBlocked, c.uploadCalls, c.uploadsBlocked, c.uploadsPassed,
            c.scoresBlocked, c.achievementsBlocked, c.platformerSavesBlocked, c.platformerSavesPassed,
            c.platformerLoadsRefused, c.journalBlocked, c.journalPassed, c.speedPinned, c.deathsTooEarly);
    }

}  // namespace gucci::safemode

using namespace gucci;

// ---- 1. Death data and playtime (Nigel's rule 1: follow safe mode)
//
// GD 2.2091 tracks every death (PlayLayer::destroyPlayer -> GJGameLevel's
// dtBumpRun / dtBumpBucket / dtAppendOrder and PlayLayer::dtBumpCell, then
// the level's pending-upload flag +0x7b8) and the level's playtime
// (dtCommitPlaytime, from destroyPlayer, levelComplete, pauseGame and onQuit,
// into the level's +0x740 / +0x744). Each skips when PlayLayer's +0x39f9 or
// +0x39fa is set. While a run is shielded, the death and each playtime commit
// run with +0x39fa raised (Silicate's NoProgress), so GD's own checks keep
// them out; the writers themselves are also held back, in case GD reaches
// one another way. (levelComplete raises it in hacks/safemode.cpp.)
namespace {
    // GD wants to write a death down.
    bool deathWriteHeld() {
        if (!PlayLayer::get() || !safemode::runShielded())
            return false;
        ++g_counts.deathWritesBlocked;
        return true;
    }

    // A shielded death where the no-progress flags' check isn't passed (macOS
    // and Android before their GD files are read; GucciBot, 2026-12-22). GD
    // records a death only from the 30th count of the level's steps on
    // (destroyPlayer, 0x5128ef and 0x512ab9), so while this is alive that count
    // reads 29 and GD leaves the death out itself: the start position history
    // too, which it writes with no function to hook (0x51293e), and on the Mac
    // the two writers that can't be hooked before its file is read.
    //
    // It needs no byte check, because it checks the place itself, before every
    // use. GD's processCommands (0x342870) puts the count a step started at
    // into m_stepCommandIndex, right beside it, then adds 2 to the count, or 1
    // for half a step. Two numbers that don't stand like that aren't GD's
    // count, and are left alone.
    class BeforeGdRecords {
    public:
        BeforeGdRecords(PlayLayer* pl, bool on) {
            if (!on)
                return;
            auto& count = pl->m_gameState.m_commandIndex;
            auto const now = static_cast<int64_t>(count);
            auto const step = now - static_cast<int64_t>(pl->m_gameState.m_stepCommandIndex);
            if (now <= kEarly || (step != 1 && step != 2))
                return;
            m_count = &count;
            m_was = count;
            count = kEarly;
            ++g_counts.deathsTooEarly;
        }
        ~BeforeGdRecords() {
            // Unless a respawn inside the call has set its own.
            if (m_count && *m_count == kEarly)
                *m_count = m_was;
        }
        BeforeGdRecords(BeforeGdRecords const&) = delete;
        BeforeGdRecords& operator=(BeforeGdRecords const&) = delete;

    private:
        static constexpr unsigned kEarly = 29;
        unsigned* m_count = nullptr;
        unsigned m_was = 0;
    };

#if GB_FEWER_GUARDS
    // GucciBot (2026-12-27): a shielded run's playtime and its deaths' "send
    // these" mark, where GD's own functions for them can't be hooked.
    // dtCommitPlaytime adds the time since the last commit to two of the
    // level's numbers and counts on from there. Four of GD's functions call it
    // (read from its Windows code: a death 0x512a76, a completion 0x506e93, a
    // pause 0x51a3f3, leaving the level 0x51b124), so around each of them the
    // numbers are put back: what a shielded run added is gone, and it doesn't
    // reach the next attempt either.
    //
    // The upload (GameLevelManager::uploadDeathData) sends the levels with that
    // mark. A shielded death doesn't get into their data (BeforeGdRecords above)
    // and doesn't set the mark here, so what goes out is what honest runs left.
    class KeepRecords {
    public:
        KeepRecords(PlayLayer* pl, bool on) {
            if (!on || !pl || !pl->m_level)
                return;
            m_level = pl->m_level;
            m_session = m_level->m_sessionPlayTime;
            m_total = m_level->m_totalPlayTime;
            m_pending = m_level->m_deathDataPendingUpload;
        }
        ~KeepRecords() {
            if (!m_level)
                return;
            if (m_level->m_totalPlayTime != m_total || m_level->m_sessionPlayTime != m_session)
                ++g_counts.playtimeShielded;
            m_level->m_sessionPlayTime = m_session;
            m_level->m_totalPlayTime = m_total;
            m_level->m_deathDataPendingUpload = m_pending;
        }
        KeepRecords(KeepRecords const&) = delete;
        KeepRecords& operator=(KeepRecords const&) = delete;

    private:
        Ref<GJGameLevel> m_level;
        int m_session = 0;
        int m_total = 0;
        bool m_pending = false;
    };
#endif
}  // namespace

class $modify(GB2209SafeDeath, PlayLayer) {
    static void onModify(auto& self) {
        // Right before GD's own: noclip and the rest decide first whether
        // there is a death at all.
        (void)self.setHookPriority("PlayLayer::destroyPlayer", Priority::VeryLate);
#if GB_FEWER_GUARDS
        (void)self.setHookPriority("PlayLayer::levelComplete", Priority::VeryLate);
        (void)self.setHookPriority("PlayLayer::pauseGame", Priority::VeryLate);
        (void)self.setHookPriority("PlayLayer::onQuit", Priority::VeryLate);
#else
        (void)self.setHookPriority("PlayLayer::dtCommitPlaytime", Priority::VeryLate);
#endif
        (void)self.setHookPriority("PlayLayer::resetLevel", Priority::VeryLate);
        addGuards(self);
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        bool const shield = safemode::runShielded();
        if (shield)
            ++g_counts.deathsShielded;
        else
            g_visit.counted = true;
        safemode::NoProgress guard(this, shield);
        BeforeGdRecords early(this, shield && !checks().flags);
#if GB_FEWER_GUARDS
        KeepRecords keep(this, shield);
#endif
        PlayLayer::destroyPlayer(player, object);
    }

#if GB_FEWER_GUARDS
    // The other three that commit the playtime (KeepRecords above); onQuit is
    // further down.
    void levelComplete() {
        KeepRecords keep(this, safemode::runShielded());
        PlayLayer::levelComplete();
    }

    void pauseGame(bool unfocused) {
        KeepRecords keep(this, safemode::runShielded());
        PlayLayer::pauseGame(unfocused);
    }
#else
    void dtCommitPlaytime() {
        bool const shield = safemode::runShielded();
        if (shield)
            ++g_counts.playtimeShielded;
        else
            g_visit.counted = true;
        // Without the byte check GD's own skip can't be asked for: hold the
        // whole commit back (resetLevel resets its baseline, +0x3b18, so the
        // held time doesn't reach the next attempt either).
        if (shield && !checks().flags)
            return;
        // The flag only: GD's playtime skip doesn't read the test-mode flag.
        safemode::NoProgress guard(this, shield, false);
        PlayLayer::dtCommitPlaytime();
    }
#endif

    // The level's practice attempt count, which 2.209 added: kept where it
    // was through a shielded reset, as safemode.cpp keeps the normal one
    // (Silicate 1.1.2's resetLevel keeps both).
    //
    // GD's session bookkeeping in resetLevel (GJGameLevel::rollSession,
    // 0x265e30, called at 0x51978e) is left alone on purpose. It only moves
    // the session's attempts (+0x6f8), start-position history (+0x718) and
    // playtime (+0x740) into the session log (+0x750 / +0x770) once the last
    // activity (+0x73c) is older than GD's timeout, then empties them, and
    // otherwise only updates the session's timestamps (+0x738 / +0x73c).
    // Every one of those fields is written only by destroyPlayer's death-data
    // block, which +0x39fa gates (0x5128c8: NoProgress raises it) and whose
    // writers are held above, and by dtCommitPlaytime, also held. So a
    // shielded run adds nothing to the session log; it can only move the
    // session's timestamps. The pass over +0x6f8 at 0x5197b1 only reads it.
    void resetLevel() {
        bool const shield = safemode::attemptShielded();
        if (!shield)
            g_visit.counted = true;
        if (!shield || !m_level)
            return PlayLayer::resetLevel();
        auto& practice = field<int>(m_level, v2091::kLevelPracticeAttempts);
        int const was = practice;
        PlayLayer::resetLevel();
        // Without its byte check, only what GD's reset has just counted up by
        // one is put back: that is the attempt count then, not some other
        // number the bindings' place could hold (GucciBot, 2026-12-22).
        if (checks().practiceAttempts || practice == was + 1)
            practice = was;
    }

#if GB_DT_BY_NAME
    int dtBumpCell(int a, int b, int c) {
        if (deathWriteHeld())
            return 0;  // destroyPlayer ignores what it returns
        return PlayLayer::dtBumpCell(a, b, c);
    }
#endif

    // The level's records as it was left, for Settings > Diagnostics: GD adds
    // the playtime on the way out.
    void onQuit() {
        Ref<GJGameLevel> const level = m_level;
        {
#if GB_FEWER_GUARDS
            KeepRecords keep(this, safemode::runShielded());
#endif
            PlayLayer::onQuit();
        }
        if (level && g_visit.open)
            g_visit.now = recordsOf(level);
        g_visit.open = false;
    }
};

class $modify(GB2209SafeDeathLevel, GJGameLevel) {
    static void onModify(auto& self) {
        addGuards(self);
    }

    // (These are the second line of defense: a shielded death doesn't reach
    // them. Where they have no known address, there is only the first.)
#if !GB_FEWER_GUARDS
    void dtBumpRun(gd::string& s, int a, int b) {
        if (deathWriteHeld())
            return;
        GJGameLevel::dtBumpRun(s, a, b);
    }
#endif

#if GB_DT_BY_NAME
    void dtBumpBucket(gd::string& s, int a) {
        if (deathWriteHeld())
            return;
        GJGameLevel::dtBumpBucket(s, a);
    }
#endif

    void dtAppendOrder(gd::string& s, int a, bool b) {
        if (deathWriteHeld())
            return;
        GJGameLevel::dtAppendOrder(s, a, b);
    }

    // ---- Platformer leaderboard times and their input recording (rule 1)
    //
    // levelComplete hands GD the time with the attempt's input recording
    // (GJBaseGameLayer's m_recordString) through saveNewScore. A shielded
    // completion runs with GD's test-mode flag up, which should already keep
    // it out; this holds it back too.
#if !GB_FEWER_GUARDS
    void saveNewScore(int value, int type, int ticks, int clicks, int coins, gd::string inputs, bool save) {
        if (PlayLayer::get() && safemode::runShielded()) {
            ++g_counts.scoresBlocked;
            note("held back a leaderboard time and its input recording (safe mode)");
            return;
        }
        GJGameLevel::saveNewScore(value, type, ticks, clicks, coins, inputs, save);
    }
#endif
};

#if GB_DT_BY_ADDRESS
// GucciBot (2026-12-22): dtBumpCell (the death markers) and dtBumpBucket (the
// deaths per percent) on the Mac, where the bindings have no address for them:
// hooked where core/gd_safety_sites.hpp says they are, once the Mac's GD file
// has been read, and only if they start the way they should.
//
// What is lost without these two: only the second line of defense. Each has
// one caller, destroyPlayer's death block, behind the no-progress flags (read
// from GD's Windows code), so a shielded death doesn't reach them. Until those
// flags' check is known, GD's count of the level's steps does the same
// (BeforeGdRecords above).
//
// If the file has no such function (its code went into destroyPlayer), there
// is nothing to hook, and the flags are what keeps it out.
namespace {
    using BumpCellFn = int (*)(PlayLayer*, int, int, int);
    using BumpBucketFn = void (*)(GJGameLevel*, gd::string&, int);

    int dtBumpCellHook(PlayLayer* self, int a, int b, int c) {
        if (deathWriteHeld())
            return 0;  // destroyPlayer ignores what it returns
        return reinterpret_cast<BumpCellFn>(geode::base::get() + v2091::kDtBumpCell.offset)(self, a, b, c);
    }

    void dtBumpBucketHook(GJGameLevel* self, gd::string& s, int a) {
        if (deathWriteHeld())
            return;
        reinterpret_cast<BumpBucketFn>(geode::base::get() + v2091::kDtBumpBucket.offset)(self, s, a);
    }
}  // namespace

$execute {
    hookAt(v2091::kDtBumpCell, &dtBumpCellHook);
    hookAt(v2091::kDtBumpBucket, &dtBumpBucketHook);
}
#endif

// GD sends the death data when a level's page opens
// (LevelInfoLayer::onEnterTransitionDidFinish), with no PlayLayer around, and
// only from a signed-in account. What it sends was kept clean above; on top
// of that, nothing is sent from a test launch, or while the Safe mode switch
// is on (nothing counts then), or while the no-progress flags' check isn't
// passed (GucciBot, 2026-12-22: nobody has seen yet that a shielded death stays
// out of the data on such a platform, and what's sent can't be taken back. GD
// keeps the data, as it does for a player who isn't signed in).
#if !GB_FEWER_GUARDS  // (iPhone: KeepRecords above has what happens there)
namespace {
    bool holdUpload() {
        return safemode::forced() || GucciEngine::get()->protectedMode || !checks().flags ||
               (PlayLayer::get() && safemode::runShielded());
    }

    bool uploadHeld() {
        ++g_counts.uploadCalls;
        if (!holdUpload()) {
            ++g_counts.uploadsPassed;
            return false;
        }
        ++g_counts.uploadsBlocked;
        note("held back GD's death-data upload");
        return true;
    }
}  // namespace
#endif

namespace {
    // The hook that asks it. The probe calls GD's upload only while it's in.
    Hook* g_uploadHook = nullptr;
}  // namespace

#if GB_FEWER_GUARDS
#elif defined(GEODE_IS_WINDOWS)
// Hooked by address: Windows' bindings give it no return type (GD's only
// caller doesn't look at one).
namespace {
    using UploadFn = void (*)(GameLevelManager*);

    void uploadDeathDataHook(GameLevelManager* self) {
        if (!uploadHeld())
            reinterpret_cast<UploadFn>(geode::base::get() + v2091::kUploadDeathData.offset)(self);
    }
}  // namespace

$execute {
    g_uploadHook = hookAt(v2091::kUploadDeathData, &uploadDeathDataHook);
}
#else
class $modify(GB2209DeathUpload, GameLevelManager) {
    static void onModify(auto& self) {
        if (auto hook = self.getHook("GameLevelManager::uploadDeathData"); hook.isOk())
            g_uploadHook = hook.unwrap();
        addGuards(self);
    }

    void uploadDeathData() {
        if (!uploadHeld())
            GameLevelManager::uploadDeathData();
    }
};
#endif

namespace {
    bool probeUpload() {
        if (!g_uploadHook || !g_uploadHook->isEnabled())
            return false;
        // Through the hook: a hooked function runs the hook first.
        [[maybe_unused]] auto* glm = GameLevelManager::sharedState();
#if GB_FEWER_GUARDS
#elif defined(GEODE_IS_WINDOWS)
        reinterpret_cast<UploadFn>(geode::base::get() + v2091::kUploadDeathData.offset)(glm);
#else
        glm->uploadDeathData();
#endif
        return true;
    }
}  // namespace

// ---- Achievements (Silicate 1.1.2: AchievementManager::reportAchievementWithID)
//
// 2.209 reports some achievements to AchievementManager directly, past
// GameManager's (whose hook is in hacks/safemode.cpp). Hooked very late, as
// Silicate does.
class $modify(GB2209SafeAchievements, AchievementManager) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("AchievementManager::reportAchievementWithID", Priority::VeryLate);
        addGuards(self);
    }

    void reportAchievementWithID(char const* id, int percent, bool dontNotify) {
        // (Never from a test launch: GD hands them to Steam in here, and a
        // test copy runs beside the owner's own Steam.)
        if (safemode::testLaunch() || (PlayLayer::get() && safemode::runShielded())) {
            ++g_counts.achievementsBlocked;
            return;
        }
        AchievementManager::reportAchievementWithID(id, percent, dontNotify);
    }
};

// ---- 4. Platformer saves (Nigel's rule 4)
//
// GD keeps a platformer level's checkpoints between visits: writePersistentSave
// (from onQuit, the practice switch, removing checkpoints, and every game save
// through GameManager / LocalLevelManager::encodeDataTo) and the save journal
// (GameLevelManager::writePlatformerSaveJournal, from onQuit). Neither is
// written while the attempt has had the bot or a cheat on. That is safe mode's
// attempt mark (hacks/safemode.cpp): a respawn at a checkpoint (practice or
// platformer) keeps it, and only a reset to the level's start with every cheat
// off clears it. So a full restart with every cheat off saves again (Nigel,
// 2026-11-19, on how a player gets back to a legit save without leaving the
// level); a cheat still on at the restart, or turned on later in that attempt,
// holds the save again, and so does a macro playing or recording. Before
// (2026-11-16 to 11-19), one cheat held the saves for the rest of the visit,
// full restarts included; leaving the level was the only way back.
//
// What a full restart keeps. GD's own removeAllCheckpoints lets go of the
// checkpoint a platformer save is made from (+0x39f0), but GucciBot's
// (hooks/hook_playlayer.cpp) doesn't call it, so after the restart that is
// still the last checkpoint the cheated attempt reached, and a quit right
// after the restart would save it. The save stays held while it's that one:
// until a checkpoint is reached in a clean attempt, or a completion lets go
// of it (levelComplete), or the level is left. Read from GD's code
// (processCheckpoints, writePersistentSave, removeAllCheckpoints).
//
// Not covered, and I'm not sure it can be without changing how a level plays:
// GD keeps a level's persistent items and timers (Item Persistence triggers)
// through a full restart, by design, and writePersistentSave saves them with
// the checkpoint (the +0x968 object's +0x370, +0x3b0 and the timers at
// +0x478: 0x518059..0x51814e; resetLevel clears only its +0x3f8 and +0x438,
// resetLevelFromStart neither). In a level that uses them, what a cheat
// changed there before the restart can still reach a later legit save.
// Leaving the level and coming back has no such gap: the held saves never
// wrote them.
//
// If +0x39f0's byte check fails or isn't known yet, the old rule: no save for
// the rest of the visit once the bot or a cheat was on.
//
// A legit run saves as normal, with the Safe mode switch on too (Nigel,
// 2026-11-17: "yes", legit platformer runs keep their progress; only bot or
// cheat runs don't). Loading a save is refused while GucciBot records or
// plays: the macro starts the level from its start.
class $modify(GB2209PlatformerSave, PlayLayer) {
    struct Fields {
        // The bot or a cheat was on at some point in this visit (only for
        // the old rule, when +0x39f0 can't be read).
        bool cheatedVisit = false;
        // GD's save checkpoint (+0x39f0) as last seen (compared, never
        // used), and whether it was placed while the attempt had the bot or
        // a cheat on.
        void* seenCheckpoint = nullptr;
        bool checkpointCheated = false;
        // GD's records as the level started were read (g_visit).
        bool started = false;
    };

    static void onModify(auto& self) {
        addGuards(self);
    }

    // This attempt has had the bot or a cheat on, or has one now. Not
    // runShielded(): the Safe mode switch (and a test launch's forced safe
    // mode) shield every run, legit or not, and rule 4 keeps a legit run's
    // save. A test launch writes none of GD's save files anyway (the
    // test-save guard, and the journal hook below).
    bool cheatedAttempt() {
        bool const cheat = live() && (safemode::cheatingNow() || safemode::tainted());
        if (cheat)
            m_fields->cheatedVisit = true;
        return cheat;
    }

    // A save checkpoint that wasn't there at the last look was placed in this
    // attempt (GD places one at a time, and holds the old one until the new
    // one is in, so two can't share an address).
    void watchSaveCheckpoint(bool cheatedAttemptNow) {
        void* const now = field<void*>(this, v2091::kPlSaveCheckpoint);
        if (now == m_fields->seenCheckpoint)
            return;
        m_fields->seenCheckpoint = now;
        m_fields->checkpointCheated = now && cheatedAttemptNow;
    }

    // Would a platformer save be held back right now?
    bool saveHeld() {
        bool const attempt = cheatedAttempt();
        if (!checks().saveCheckpoint)
            return m_fields->cheatedVisit;
        watchSaveCheckpoint(attempt);
        return attempt || m_fields->checkpointCheated;
    }

    // For the probe: the save checkpoint there now was placed with the bot or
    // a cheat on.
    bool saveCheckpointCheated() {
        (void)saveHeld();
        return checks().saveCheckpoint && m_fields->checkpointCheated;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        (void)saveHeld();
        if (!m_fields->started && m_level && mayReadRecords()) {
            m_fields->started = true;
            auto const now = recordsOf(m_level);
            g_visit = {true, true, false, m_level->m_levelID.value(), m_level->m_levelType, now, now};
        }
        // GucciBot (2026-12-24): from its first tick on a run that counts moves
        // them (its jumps do at once). Before, only a death, a pause or a reset
        // said so, and an honest first attempt read "GD's records moved".
        if (!g_visit.counted && !safemode::runShielded())
            g_visit.counted = true;
    }

    // Looked at before the reset too, while the attempt that placed a new
    // save checkpoint is still the one whose mark counts.
    void resetLevel() {
        (void)saveHeld();
        PlayLayer::resetLevel();
    }

    void writePersistentSave() {
        bool const attempt = cheatedAttempt();
        if (saveHeld()) {
            ++g_counts.platformerSavesBlocked;
            note(attempt ? "no platformer save: the bot or a cheat was on in this attempt"
                 : !checks().saveCheckpoint
                     ? "no platformer save: the bot or a cheat was on since the level was opened"
                     : "no platformer save: its checkpoint was reached with the bot or a cheat on");
            return;
        }
        ++g_counts.platformerSavesPassed;
        PlayLayer::writePersistentSave();
    }

    void loadPersistentCheckpoint(gd::string& save) {
        auto* gb = GucciEngine::get();
        if (live() && (gb->isRecording() || gb->isPlaying())) {
            ++g_counts.platformerLoadsRefused;
            note("platformer save not loaded: GucciBot is recording or playing");
            Loader::get()->queueInMainThread([] {
                Notification::create("Platformer save not loaded: a macro is recording or playing",
                                     NotificationIcon::Info, 3.f)
                    ->show();
            });
            return;
        }
        PlayLayer::loadPersistentCheckpoint(save);
        // The checkpoint GD just loaded is the save's own, not one this visit
        // placed.
        if (checks().saveCheckpoint) {
            m_fields->seenCheckpoint = field<void*>(this, v2091::kPlSaveCheckpoint);
            m_fields->checkpointCheated = false;
        }
    }
};

// (On iPhone GD writes its journal by itself: what it writes there is the
// level's own save text and numbers, which a held writePersistentSave and the
// other guards have left as they were. Read from its Windows code, 0x223320.)
#if !GB_FEWER_GUARDS
class $modify(GB2209PlatformerJournal, GameLevelManager) {
    static void onModify(auto& self) {
        addGuards(self);
    }

    void writePlatformerSaveJournal(GJGameLevel* level) {
        bool hold = safemode::testLaunch();  // a test launch writes none of GD's saves
        if (auto* pl = PlayLayer::get())
            hold = static_cast<GB2209PlatformerSave*>(pl)->saveHeld() || hold;
        if (hold) {
            ++g_counts.journalBlocked;
            return;
        }
        ++g_counts.journalPassed;
        GameLevelManager::writePlatformerSaveJournal(level);
    }
};
#endif

// ---- 2. GD's own speed (Nigel's rule 2, Silicate 1.1.2's way)
//
// While GucciBot is in charge, GD's own speed stays 1x: GucciBot's speed is the
// only one, so a macro records and plays at one known speed. GD's speed slider
// (pause menu) and its speed keys move GucciBot's speed instead, in GD's 0.1x
// steps from 0.1x to 2x. Any speed but 1x is a cheat (safemode.cpp reads
// GucciBot's speed already). With GucciBot switched off, GD's slider and keys
// are GD's again.
//
// Unlike GD's own speed (a per-layer value that starts at 1x on every level),
// the speed set this way is GucciBot's Game speed, which is saved, as
// Silicate saves its speed setting (updater.speedhack): it stays on later
// levels and launches until it's set back to 1x, with the cheat mark on while
// it isn't 1x. (GD's speed keys act only in editor levels, UILayer::
// handleAction 0x672bfb / 0x672c58.)
namespace {
    constexpr double kMinSpeed = 0.1;
    constexpr double kMaxSpeed = 2.0;
    constexpr double kSpeedSteps = 10.0;

    double roundToStep(double speed) {
        return std::round(speed * kSpeedSteps) / kSpeedSteps;
    }

    std::string formatSpeed(double speed) {
        auto text = fmt::format("{:.2f}", speed);
        if (text.ends_with('0'))
            text.pop_back();
        return text + "x";
    }

    void setBotSpeed(double speed) {
        GucciEngine::get()->updater.m_speedhack = speed;
        Mod::get()->setSavedValue<double>("eng_speed", speed);  // as the menu's Game speed box saves it
    }

    // One press of a speed key.
    void stepBotSpeed(double step) {
        setBotSpeed(std::max(kMinSpeed, roundToStep(GucciEngine::get()->updater.m_speedhack + step)));
    }
}  // namespace

class $modify(GB2209SpeedPin, GJBaseGameLayer) {
    static void onModify(auto& self) {
        addGuards(self);
    }

    void applyTimeWarp(float timeWarp) {
        if (live() && checks().speed) {
            auto& speed = field<float>(this, v2091::kGblSpeed);
            auto& music = field<float>(this, v2091::kGblMusicSpeed);
            if (speed != 1.f || music != 1.f) {
                speed = 1.f;
                music = 1.f;
                ++g_counts.speedPinned;
                if (auto* pl = PlayLayer::get(); pl && static_cast<GJBaseGameLayer*>(pl) == this)
                    pl->updateTestModeLabel();
            }
        }
        GJBaseGameLayer::applyTimeWarp(timeWarp);
    }
};

class $modify(GB2209SpeedSlider, TimeSpeedControl) {
    static void onModify(auto& self) {
        addGuards(self);
    }

    bool init(GJBaseGameLayer* gameLayer) {
        if (!TimeSpeedControl::init(gameLayer))
            return false;
        if (live()) {
            double const speed = GucciEngine::get()->updater.m_speedhack;
            float const value =
                static_cast<float>((std::clamp(speed, kMinSpeed, kMaxSpeed) - kMinSpeed) / (kMaxSpeed - kMinSpeed));
            if (m_slider)
                m_slider->setValue(value);
            if (m_speedLabel)
                m_speedLabel->setString(formatSpeed(speed).c_str());
        }
        return true;
    }

    // What the slider calls as it moves: GD's init hands it this one, and
    // nothing else in GD uses it. Hooked like anything else since GucciBot
    // (2026-12-22): the bindings GucciBot started with had no return type for
    // it, so the slider's thumb was pointed at a handler of GucciBot's, which
    // called GD's by address.
    void timeSliderChanged(CCObject* sender) {
        if (!live())
            return TimeSpeedControl::timeSliderChanged(sender);
        float const value = static_cast<SliderThumb*>(sender)->getValue();
        double const speed = roundToStep(value * (kMaxSpeed - kMinSpeed) + kMinSpeed);
        setBotSpeed(speed);
        if (m_speedLabel)
            m_speedLabel->setString(formatSpeed(speed).c_str());
    }
};

#if GB_GD2091_SITES
// The speed up / down keys (UILayer::handleAction, actions 10022 / 10023),
// right before GD adds the step to its own speed: the step goes to GucciBot's
// speed and GD's speed code is skipped (Silicate 1.1.2's speedKeybind
// midhook, same address and bytes).
namespace {
    void speedKeybindMidhook(SafetyHookContext& ctx) {
        if (!live())
            return;
        stepBotSpeed(ctx.xmm0.f32[0]);
        ctx.rip = geode::base::get() + v2091::kSpeedKeybindDone.offset;
    }
}  // namespace

$execute {
    auto const base = geode::base::get();
    // The spot it jumps to is checked too, before anything goes in.
    if (!standDownBot() && !siteHolds(v2091::kSpeedKeybindDone)) {
        ++g_midhookAttempts;
        ++g_midhookFailures;
        return;
    }
    util_guarded_midhook(base + v2091::kSpeedKeybind.offset, v2091::kSpeedKeybind.expect, v2091::kSpeedKeybind.name,
                         speedKeybindMidhook);
}
#else
// GucciBot (2026-12-22): the same two keys on macOS, Android and iOS, which have no
// midhooks. GD's own rule for them (read from its Windows code, 0x672be5 to
// 0x672da4) with the step going to GucciBot's speed instead: they act when the
// key goes down, in the editor's playtest or in a level from the editor, and
// they count as handled whether they act or not.
class $modify(GB2209SpeedKeys, UILayer) {
    static void onModify(auto& self) {
        addGuards(self);
    }

    bool handleAction(int action, bool down, double timestamp) {
        bool const faster = action == static_cast<int>(GJActionID::TestModeIncrease);
        bool const slower = action == static_cast<int>(GJActionID::TestModeDecrease);
        if ((!faster && !slower) || !live())
            return UILayer::handleAction(action, down, timestamp);
        auto* pl = PlayLayer::get();
        bool const inEditor = m_editorMode || (pl && pl->m_level && pl->m_level->m_levelType == GJLevelType::Editor);
        if (down && m_gameLayer && inEditor)
            stepBotSpeed(faster ? 1.0 / kSpeedSteps : -1.0 / kSpeedSteps);
        return true;
    }
};
#endif

// ---- What Settings > Diagnostics says (GucciBot, 2026-12-22;
// hacks/safety_report.hpp has the words, ui/pages/safety_card.cpp draws it)

namespace {
    using safereport::GuardIs;

    char const* platformName() {
#if defined(GEODE_IS_WINDOWS)
        return "Windows";
#elif defined(GEODE_IS_INTEL_MAC)
        return "Mac (Intel)";
#elif defined(GEODE_IS_ARM_MAC)
        return "Mac (Apple silicon)";
#elif defined(GEODE_IS_ANDROID64)
        return "Android (64-bit)";
#elif defined(GEODE_IS_IOS)
        return "iPhone or iPad";
#else
        return "Android (32-bit)";
#endif
    }

    safereport::State stateOf(Check c) {
        return c                           ? safereport::State::Passed
               : c.state == Check::Failed ? safereport::State::Failed
                                          : safereport::State::NotKnown;
    }

    // A guard on hooks the bindings place, with the byte check it works through.
    GuardIs guardIs(std::initializer_list<std::string_view> hooks, Check needs = {Check::Passed}) {
        for (auto name : hooks)
            if (!hookIn(name))
                return GuardIs::Missing;
        return needs ? GuardIs::In : needs.state == Check::Failed ? GuardIs::CheckFailed : GuardIs::Waiting;
    }

    // ... and one that does its work another way while that check isn't known.
    GuardIs guardEitherWay(std::initializer_list<std::string_view> hooks, Check needs) {
        auto const is = guardIs(hooks, needs);
        return is == GuardIs::Waiting ? GuardIs::InForNow : is;
    }

#if GB_FEWER_GUARDS
    // ... and one whose function has no known address: the hooks that do its work.
    GuardIs guardAround(std::initializer_list<std::string_view> hooks) {
        auto const is = guardIs(hooks);
        return is == GuardIs::In ? GuardIs::AnotherWay : is;
    }
#endif

#if GB_DT_BY_ADDRESS
    // ... and one hooked by address.
    GuardIs guardAt(gucci::gdaddr::GuardedSite const& s) {
        if (s.offset == v2091::kNoSuchFunction)
            return GuardIs::NothingToHook;
        if (s.expect.size() == 0)
            return GuardIs::Waiting;
        return guardIs({s.name});
    }
#endif
}  // namespace

void safemode::watchRecords() {
    g_recordsAsked = true;
}

bool safemode::recordsWatched() {
    return mayReadRecords();
}

safereport::Report safemode::safetyReport() {
    auto const& k = checks();
    auto const& c = g_counts;
    safereport::Facts f;
    std::string const build = GB_BUILD_LABEL;  // "2026-12-22-a (what changed)": its name is enough here
    f.about = fmt::format("{}, build {}, {}", buildLabel(), build.substr(0, build.find(' ')), platformName());
    f.off = !live();
    f.deathsHeld = !GB_FEWER_GUARDS;

    f.checks = {
        {"No-progress flags", stateOf(k.flags)},
        {"GD's speed", stateOf(k.speed)},
        {"Ignore Damage", stateOf(k.ignoreOff)},
        {"Practice attempts", stateOf(k.practiceAttempts)},
        {"Platformer save's checkpoint", stateOf(k.saveCheckpoint)},
    };
    f.guards = {
        {"Deaths", guardEitherWay({"PlayLayer::destroyPlayer"}, k.flags)},
        {"Order of deaths", guardIs({"GJGameLevel::dtAppendOrder"})},
#if GB_FEWER_GUARDS
        {"Deaths from a start position", guardAround({"PlayLayer::destroyPlayer"})},
        {"Deaths per percent", guardAround({"PlayLayer::destroyPlayer"})},
        {"Death markers", guardAround({"PlayLayer::destroyPlayer"})},
        {"Death-data upload", guardAround({"PlayLayer::destroyPlayer"})},
        {"Playtime", guardAround({"PlayLayer::destroyPlayer", "PlayLayer::levelComplete", "PlayLayer::pauseGame",
                                  "PlayLayer::onQuit"})},
        {"Leaderboard times", guardAround({"PlayLayer::levelComplete"})},
#else
        {"Deaths from a start position", guardIs({"GJGameLevel::dtBumpRun"})},
#if GB_DT_BY_ADDRESS
        {"Deaths per percent", guardAt(v2091::kDtBumpBucket)},
        {"Death markers", guardAt(v2091::kDtBumpCell)},
#else
        {"Deaths per percent", guardIs({"GJGameLevel::dtBumpBucket"})},
        {"Death markers", guardIs({"PlayLayer::dtBumpCell"})},
#endif
        {"Death-data upload", guardIs({"GameLevelManager::uploadDeathData"})},
        {"Playtime", guardIs({"PlayLayer::dtCommitPlaytime"})},
        {"Leaderboard times", guardIs({"GJGameLevel::saveNewScore"})},
#endif
        {"Practice attempts", guardEitherWay({"PlayLayer::resetLevel"}, k.practiceAttempts)},
        {"Achievements", guardIs({"AchievementManager::reportAchievementWithID"})},
        {"Platformer saves", guardEitherWay({"PlayLayer::writePersistentSave", "PlayLayer::loadPersistentCheckpoint",
                                             "PlayLayer::postUpdate", "PlayLayer::resetLevel"},
                                            k.saveCheckpoint)},
#if GB_FEWER_GUARDS
        {"Platformer save journal", guardAround({"PlayLayer::writePersistentSave"})},
#else
        {"Platformer save journal", guardIs({"GameLevelManager::writePlatformerSaveJournal"})},
#endif
        {"GD's speed held at 1x", guardEitherWay({"GJBaseGameLayer::applyTimeWarp"}, k.speed)},
        {"GD's speed slider", guardIs({"TimeSpeedControl::init", "TimeSpeedControl::timeSliderChanged"})},
#if GB_GD2091_SITES
        {"GD's speed keys", midhookLive(v2091::kSpeedKeybind.name) ? GuardIs::In : GuardIs::Missing},
#else
        {"GD's speed keys", guardIs({"UILayer::handleAction"})},
#endif
        {"GD's Ignore Damage", guardEitherWay({}, k.ignoreOff)},
    };
    f.counts = {
        {"Deaths shielded", c.deathsShielded},
        {"Death writes held back", c.deathWritesBlocked},
        {"Playtime held back", c.playtimeShielded},
        {"Uploads held back", c.uploadsBlocked},
        {"Uploads sent", c.uploadsPassed},
        {"Leaderboard times held back", c.scoresBlocked},
        {"Achievements held back", c.achievementsBlocked},
        {"Platformer saves held back", c.platformerSavesBlocked + c.journalBlocked},
        {"Platformer saves written", c.platformerSavesPassed + c.journalPassed},
        {"Platformer saves not loaded", c.platformerLoadsRefused},
        {"GD's speed put back to 1x", c.speedPinned},
    };

    auto* pl = PlayLayer::get();
    if (g_visit.open && pl && pl->m_level)
        g_visit.now = recordsOf(pl->m_level);
    auto& l = f.level;
    l.watched = mayReadRecords();
    l.seen = g_visit.seen;
    l.open = g_visit.open && pl;
    l.id = g_visit.id;
    l.kind = g_visit.type == GJLevelType::Main     ? "main level"
             : g_visit.type == GJLevelType::Editor ? "editor level"
                                                   : "online level";
    l.start = g_visit.start;
    l.now = g_visit.now;
    l.counted = g_visit.counted;
    if (pl) {
        l.speedKnown = static_cast<bool>(k.speed);
        if (k.speed)
            l.gdSpeed = field<float>(pl, v2091::kGblSpeed);
        l.ignoreKnown = static_cast<bool>(k.ignoreOff);
        l.ignoreDamage = safemode::gdIgnoreDamageOn();
    }
    return safereport::write(f);
}

// The byte checks as soon as the game is up, and which guards aren't in, for
// Geode's log.
$on_mod(Loaded) {
    Loader::get()->queueInMainThread([] {
        auto const r = safemode::safetyReport();
        log::info("[safety 2.2091] {} ({})", r.verdict, r.about);
        for (auto const& s : r.sections)
            if (s.details)
                for (auto const& line : s.lines)
                    if (line.mark == safereport::Mark::Wait || line.mark == safereport::Mark::Bad)
                        log::warn("[safety 2.2091] {}", line.text);
    });
}

// ---- Assistant Access's safety2209_probe (tests only)

namespace {
    template <class S>
    std::string strInfo(S const& from) {
        std::string const s(from);  // gd::string or std::string
        return fmt::format("{}:{:08x}", s.size(), safereport::fingerprint(s));
    }

    template <class T>
    T* findNode(CCNode* node) {
        if (!node)
            return nullptr;
        if (auto* hit = typeinfo_cast<T*>(node))
            return hit;
        for (auto* child : CCArrayExt<CCNode*>(node->getChildren()))
            if (auto* hit = findNode<T>(child))
                return hit;
        return nullptr;
    }
}  // namespace

std::string gucci::safemode::probeLevel() {
    std::string out;
    auto* pl = PlayLayer::get();
    // The last level read stays readable after the level is left (playtime
    // through quit).
    static geode::Ref<GJGameLevel> s_last;
    if (pl && pl->m_level)
        s_last = pl->m_level;
    if (!pl && s_last)
        out += "(left the level) ";
    if (s_last) {
        auto* l = s_last.data();
        out += fmt::format(
            "level id={} type={} deathsPerPercent={} startPosDeaths={} sessionAttempts={} startPosHistory={} "
            "deathMarkers={} pending={} sessionLog={} compressedSessionLog={} sessionPlay={} totalPlay={} "
            "practiceAttempts={} attempts={} jumps={} normal={} practice={} orbs={} newNormal2={} attemptTime={} "
            "bestTime={} inputsTime={} platformerSaveReplay={}; ",
            l->m_levelID.value(), static_cast<int>(l->m_levelType), strInfo(l->m_deathsPerPercent),
            strInfo(l->m_startPosDeathCounts), strInfo(l->m_currentSessionAttempts),
            strInfo(l->m_startPosAttemptHistory), strInfo(l->m_deathMarkers), l->m_deathDataPendingUpload,
            strInfo(l->m_sessionLog), strInfo(l->m_compressedSessionLog), l->m_sessionPlayTime, l->m_totalPlayTime,
            l->m_practiceAttempts, l->m_attempts.value(), l->m_jumps.value(), l->m_normalPercent.value(),
            l->m_practicePercent, l->m_orbCompletion.value(), l->m_newNormalPercent2.value(),
            l->m_attemptTime.value(), l->m_bestTime, strInfo(l->m_inputsTime), strInfo(l->m_platformerSaveReplay));
        if (pl)
            out += fmt::format("layer gdSpeed={} gdMusicSpeed={} ignoreDamage={} ignoreOn={} ignoreVar={} speedFlag={} "
                               "testMode={} gdOwnCheat={} tainted={} checkpoints={}; ",
                               checks().speed ? field<float>(pl, v2091::kGblSpeed) : -1.f,
                               checks().speed ? field<float>(pl, v2091::kGblMusicSpeed) : -1.f,
                               checks().flags && field<bool>(pl, v2091::kPlIgnoreDamageUsed),
                               safemode::gdIgnoreDamageOn(), GameManager::get()->getGameVariable(kIgnoreDamageVar),
                               checks().flags && field<bool>(pl, v2091::kPlSpeedChanged), pl->m_isTestMode,
                               safemode::gdOwnCheat(), safemode::tainted(),
                               pl->m_checkpointArray ? pl->m_checkpointArray->count() : 0u);
        if (pl) {
            // Rule 4: would a platformer save be held back right now, is GD's
            // save checkpoint there, and was it placed with a cheat on?
            auto* save = static_cast<GB2209PlatformerSave*>(pl);
            out += fmt::format("saveHeld={} saveCp={} saveCpCheated={} platformer={} "
                               "platformerCheckpoints={} practice={}; ",
                               save->saveHeld(),
                               checks().saveCheckpoint && field<void*>(pl, v2091::kPlSaveCheckpoint) != nullptr,
                               save->saveCheckpointCheated(), pl->m_isPlatformer,
                               GucciEngine::get()->practiceFix.m_platformerCheckpoints.size(), pl->m_isPracticeMode);
            // GD's own no-progress marks and its count of the level's steps as
            // they are, whatever "checks:" has the guards believe.
            auto const& real = realChecks();
            out += fmt::format("markIgnore={} markSpeed={} markGdSpeed={} step={} stepStart={} startPos={} shielded={} "
                               "counts={} verified={}; ",
                               real.flags && field<bool>(pl, v2091::kPlIgnoreDamageUsed),
                               real.flags && field<bool>(pl, v2091::kPlSpeedChanged),
                               real.speed ? field<float>(pl, v2091::kGblSpeed) : -1.f, pl->m_gameState.m_commandIndex,
                               pl->m_gameState.m_stepCommandIndex, pl->m_startPosObject != nullptr,
                               safemode::runShielded(), safemode::testCounts(), l->m_isVerified.value());
        }
        if (l->m_levelType == GJLevelType::Main)
            out += fmt::format("completedMain={}; ",
                               GameStatsManager::sharedState()->hasCompletedMainLevel(l->m_levelID.value()));
    } else {
        out += "no level; ";
    }
    auto* gsm = GameStatsManager::sharedState();
    out += "stats";
    for (int k = 1; k <= 40; ++k) {
        int const v = gsm->getStat(std::to_string(k).c_str());
        if (v)
            out += fmt::format(" {}={}", k, v);
    }
    out += fmt::format("; completedLevels={}", gsm->m_completedLevels ? gsm->m_completedLevels->count() : 0u);
    auto* am = AchievementManager::sharedState();
    out += fmt::format("; achievements={}", am->m_reportedAchievements ? am->m_reportedAchievements->count() : 0u);
    out += fmt::format("; botSpeed={}", GucciEngine::get()->updater.m_speedhack);
    return out;
}

// Actions (a test launch only; mcp/test_settings.cpp checks):
//   upload             GD's death-data upload through the guard (held back)
//   noflag_on/_off     the control run's switch (g_testNoFlag above)
//   checks:<state>     every byte check as if it were unknown or failed; real
//                      puts the true ones back (g_testChecks above)
//   counts_on/_off     attempts count as a player's do, in the game's memory
//                      only (g_testCounts above)
//   pause              PlayLayer::pauseGame, as GD's pause button
//   resume             the pause menu's Resume
//   complete           PlayLayer::levelComplete, as the end of the level calls it
//   speed_key:<id>     UILayer::handleAction(<id>) down and up, as GD's keybinds
//   speed_key_ed:<id>  the same as in an editor level (GD's speed keys act only there)
//   slider:<0..1>      a TimeSpeedControl made for the level, its slider set and moved
//   gd_speed:<x>       GD's own speed written as its slider would (no GucciBot hook)
//   ignore_damage      GD's Ignore Damage turned on, as its keybind does
//   checkpoint         a checkpoint stored where the player is (as practice's)
//   pcheckpoint:<n>    the level's n-th platformer checkpoint (from 0, in the
//                      level's object list) activated as touching it does
//                      (PlayLayer::checkpointActivated); GD's processCheckpoints
//                      places the checkpoint on the next tick
//   savecp             GucciBot's newest platformer checkpoint made the one a
//                      platformer save is written from (+0x39f0), as GD does
//                      in a level that isn't a main level
//   respawn            PlayLayer::resetLevel, as a death's respawn calls it
//   restart            PlayLayer::resetLevelFromStart (the checkpoints go)
std::string gucci::safemode::probeAction(std::string const& action) {
    auto* pl = PlayLayer::get();
    auto arg = [&](char const* prefix) -> std::optional<std::string> {
        std::string_view const p = prefix;
        if (action.size() > p.size() && action.compare(0, p.size(), p) == 0)
            return action.substr(p.size());
        return std::nullopt;
    };
    if (action == "upload")
        return probeUpload() ? "" : "the upload guard isn't in (see the log)";
    if (action == "noflag_on" || action == "noflag_off") {
        g_testNoFlag = action == "noflag_on";
        return "";
    }
    if (action == "counts_on" || action == "counts_off") {
        bool const on = action == "counts_on";
        if (on && GJAccountManager::sharedState()->m_accountID > 0)
            return "this copy is signed in to a GD account: its attempts stay held";
        if (on && !hookIn("AchievementManager::reportAchievementWithID"))
            return "the achievements' hook isn't in, and what counts could reach Steam";
        g_testCounts = on;
        return "";
    }
    if (auto state = arg("checks:")) {
        if (*state == "real")
            g_testChecks.reset();
        else if (*state == "unknown")
            g_testChecks = Check::NotKnown;
        else if (*state == "failed")
            g_testChecks = Check::Failed;
        else
            return "checks: is unknown, failed or real";
        return "";
    }
    if (!pl)
        return "no level is open";
    if (action == "pause") {
        pl->pauseGame(false);
        return "";
    }
    if (action == "resume") {
        auto* pause = findNode<PauseLayer>(CCDirector::get()->getRunningScene());
        if (!pause)
            return "no pause menu on screen";
        pause->onResume(nullptr);
        return "";
    }
    if (action == "complete") {
        pl->levelComplete();
        return "";
    }
    // UILayer::handleAction itself, not through the vtable. GucciBot
    // (2026-12-22): through the bindings, which hand it the part of UILayer it
    // belongs to (CCKeyboardDelegate, its second base). It was called by its
    // Windows address with the UILayer, so GD read other fields than it meant.
    auto handleAction = [&](int n, bool down) {
        pl->m_uiLayer->UILayer::handleAction(n, down, 0.0);
    };
    if (auto id = arg("speed_key:")) {
        if (!pl->m_uiLayer)
            return "no UILayer";
        int const n = std::atoi(id->c_str());
        handleAction(n, true);
        handleAction(n, false);
        return "";
    }
    if (auto id = arg("speed_key_ed:")) {
        // GD's speed keys act only in the editor's playtest (m_editorMode) or
        // when the level's type is Editor. A main level stands in for one
        // here: the flag is set for the two calls and put back.
        if (!pl->m_uiLayer)
            return "no UILayer";
        int const n = std::atoi(id->c_str());
        bool const was = pl->m_uiLayer->m_editorMode;
        pl->m_uiLayer->m_editorMode = true;
        handleAction(n, true);
        handleAction(n, false);
        pl->m_uiLayer->m_editorMode = was;
        return "";
    }
    if (auto v = arg("slider:")) {
        auto* control = TimeSpeedControl::create(pl);
        if (!control || !control->m_slider || !control->m_slider->m_touchLogic ||
            !control->m_slider->m_touchLogic->m_thumb)
            return "TimeSpeedControl or its slider wasn't made";
        pl->addChild(control);
        control->m_slider->setValue(static_cast<float>(std::atof(v->c_str())));
        control->m_slider->m_touchLogic->m_thumb->activate();
        std::string const label = control->m_speedLabel ? control->m_speedLabel->getString() : "";
        control->removeFromParent();
        log::info("[safety 2.2091] probe slider: label after the move '{}'", label);
        return "";
    }
    if (auto v = arg("gd_speed:")) {
        if (!checks().speed)
            return "the speed byte check failed";
        float const speed = static_cast<float>(std::atof(v->c_str()));
        field<float>(pl, v2091::kGblSpeed) = speed;
        field<float>(pl, v2091::kGblMusicSpeed) = speed;
        return "";
    }
    if (action == "checkpoint") {
        auto* cp = pl->createCheckpoint();
        if (!cp)
            return "no checkpoint made";
        pl->storeCheckpoint(cp);
        return "";
    }
    if (auto n = arg("pcheckpoint:")) {
        if (!pl->m_isPlatformer)
            return "not a platformer level";
        int const want = std::atoi(n->c_str());
        int seen = 0;
        CheckpointGameObject* found = nullptr;
        if (pl->m_objects)
            for (auto* obj : CCArrayExt<GameObject*>(pl->m_objects))
                if (auto* cp = typeinfo_cast<CheckpointGameObject*>(obj); cp && seen++ == want) {
                    found = cp;
                    break;
                }
        if (!found)
            return fmt::format("the level has {} platformer checkpoints, no number {}", seen, want);
        pl->checkpointActivated(found);
        return "";
    }
    if (action == "savecp") {
        // GD's processCheckpoints keeps the checkpoint it just placed at
        // +0x39f0 (what a platformer save is made from) only in a level that
        // isn't one of RobTop's (+0x280: `cmp dword [level+0x4c4], 1; je`),
        // so a test on a main level never gets one. This stores GucciBot's
        // newest platformer checkpoint there the way processCheckpoints does
        // (+0x308..+0x32c: the new one retained, the old one released).
        if (!checks().saveCheckpoint)
            return "the save checkpoint byte check failed";
        auto const& placed = GucciEngine::get()->practiceFix.m_platformerCheckpoints;
        if (placed.empty() || !placed.back().first)
            return "no platformer checkpoint placed yet (pcheckpoint first)";
        auto* cp = placed.back().first;
        auto*& slot = field<CheckpointObject*>(pl, v2091::kPlSaveCheckpoint);
        if (slot != cp) {
            cp->retain();
            if (slot)
                slot->release();
            slot = cp;
        }
        return "";
    }
    if (action == "respawn") {
        pl->resetLevel();
        return "";
    }
    if (action == "restart") {
        pl->resetLevelFromStart();
        return "";
    }
    if (action == "ignore_damage") {
        if (!checks().ignoreOff)
            return "the Ignore Damage byte check failed";
        // As UILayer::handleAction's Ignore Damage keybind writes them (0x671ce7),
        // the setting with them.
        GameManager::get()->setGameVariable(kIgnoreDamageVar, true);
        field<bool>(pl, v2091::kGblIgnoreDamage) = true;
        field<bool>(pl, v2091::kPlIgnoreDamageUsed) = true;
        if (pl->m_player1)
            field<bool>(pl->m_player1, v2091::kPlayerIgnoreDamage) = true;
        if (pl->m_player2)
            field<bool>(pl->m_player2, v2091::kPlayerIgnoreDamage) = true;
        pl->updateTestModeLabel();
        return "";
    }
    return "unknown action '" + action + "'";
}

#endif  // GB_SAFETY_2209
