#include "framewindow.hpp"
#include "core/geode_compat.hpp" // gucci::pathToString
#include "core/GucciBot.hpp"
#include "core/log_rotate.hpp"
#include "tools/band_path.hpp"
#include "tools/json_parse.hpp"
#include "hacks/safemode_2209.hpp"  // GB_SAFETY_2209: GD 2.2091's Ignore Damage (gdIgnoreDamage)
#include "trailbuf/trailbuf.hpp"
#include "visual/eyes.hpp"
#include "visual/meter.hpp"
#include "visual/overlay.hpp"

#include "band_pick.hpp"
#include "cbf.hpp"
#include "fw_settings_store.hpp"
#include "default_look.hpp"
#include "release_rules.hpp"

#include <limits>

#include <Geode/Geode.hpp>
#include <Geode/binding/CheckpointObject.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#ifdef _WIN32
#include <io.h>  // _commit (writeResults)
#else
#include <unistd.h>  // fsync (writeResults)
#endif
#include <fstream>
#include <functional>
#include <optional>
#include <numeric>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <matjson.hpp>


using namespace geode::prelude;

using Clock = std::chrono::steady_clock;

static constexpr uint32_t MAX_STEPS_PER_LEG = 200000;

static Clock::time_point g_deadline;

struct ScopeTimer {
    long long& total;
    Clock::time_point start = Clock::now();

    ~ScopeTimer() {
        total += std::chrono::duration_cast<std::chrono::nanoseconds>(
                     Clock::now() - start)
                     .count();
    }
};

// Last frame seen by the nominal-leg trace, to spot a leg stepping out of
// step with the capture. Diagnostic only. Forgotten at every restore and
// replay from frame 0, so a rewind isn't read as a jump.
static uint32_t g_traceLastFrame = UINT32_MAX;

static std::ofstream g_fwLog;

// guccibot_fw.log, one file per launch (2026-11-10, test pass bug 4). It used
// to append forever with a flush on every line: the test save's copy reached
// 101 MB, and since -k every Calculate run's detail goes there too (20,407
// lines for a 5-input run). Now:
// - each launch starts it fresh, and the launch before's log is kept as
//   guccibot_fw.old.log, so testing and then relaunching still leaves the run
//   you were about to read (why it appended in the first place);
// - a launch writes at most kFwLogCap. Past that only the important lines (the
//   FWWARN warnings, not FWFILEWARN's, and each run's [fw][finish] summary) go
//   in, up to kFwLogHardCap,
//   so one launch can't fill the disk and the summaries still land;
// - every line is flushed, as before -p, so the lines just before a crash or
//   a hang are on disk (-p buffered them, and a crash could lose that tail);
// - the file is opened to append. If the last log can't be moved aside
//   (another game sharing this save folder has it open, see
//   core/log_rotate.hpp), this launch appends to it after a banner saying
//   why, so neither game's lines are lost. After a move it's a new file.
static constexpr std::uintmax_t kFwLogCap = 50ull << 20;
static constexpr std::uintmax_t kFwLogHardCap = 55ull << 20;
static std::uintmax_t g_fwLogBytes = 0;
static bool g_fwLogCapped = false;

static void fwLogOpen() {
    auto const dir = gucci::stdPath(geode::Mod::get()->getSaveDir());
    auto const path = dir / "guccibot_fw.log";
    auto const old = dir / "guccibot_fw.old.log";
    auto const why = gucci::logrotate::rotate(path, old);
    g_fwLog.open(path, std::ios::out | std::ios::app);
    if (!g_fwLog.is_open()) {
        // Tried once a launch (fwFileLog): nothing goes to it this launch.
        geode::log::warn("[fw] couldn't open {}: no frame-window log this launch", path.string());
        if (!why.empty())
            geode::log::warn("[fw] couldn't keep the last log as {} ({})", old.string(), why);
        return;
    }
    if (!why.empty()) {
        geode::log::warn("[fw] couldn't keep the last log as {} ({}): appending to it instead",
                         old.string(),
                         why);
        g_fwLog << gucci::logrotate::banner(why) << std::flush;
    }
    geode::log::info("[fw] log file at: {} (the last launch's: {})", path.string(), old.filename().string());
}

void fwFileLog(std::string const& line, bool important = false) {
    if (!g_fwLog.is_open()) {
        static bool tried = false;
        if (tried)
            return;
        tried = true;
        fwLogOpen();
        if (!g_fwLog.is_open())
            return;
    }
    if (g_fwLogBytes >= kFwLogCap && !g_fwLogCapped) {
        g_fwLogCapped = true;
        g_fwLog << "===== this launch's log reached " << (kFwLogCap >> 20)
                << " MB: from here on only the warnings that also go to Geode's log, and run summaries "
                   "([fw][finish]); file-only warnings like [fw][statediff] stop here =====\n";
        g_fwLog.flush();
        geode::log::warn("[fw] guccibot_fw.log reached {} MB this launch: only the warnings in this log and "
                         "run summaries are written there from here on",
                         kFwLogCap >> 20);
    }
    if (g_fwLogCapped && (!important || g_fwLogBytes >= kFwLogHardCap))
        return;
    g_fwLog << line << '\n' << std::flush;
    g_fwLogBytes += line.size() + 1;
}

void gucci::fwEngineLog(std::string const& line) {
    fwFileLog(line);
}

// What a run did is read from guccibot_fw.log in the mod's save directory
// (fwFileLog above: one file per launch, the last launch's kept as
// guccibot_fw.old.log). FWWARN goes to Geode's log and the file; FWLOG only
// while Verbose Log is on, and FWFILEWARN always, both to the file only; each
// run's [fw][finish] line to both. Past the size cap only FWWARN's warnings and
// the [fw][finish] lines are written.
void fwFileLog(std::string const& line, bool important);

#define FWWARN(...)                                  do {                                                    auto const fww_ = fmt::format(__VA_ARGS__);         geode::log::warn("{}", fww_);                       fwFileLog("WARN " + fww_, true);                } while (0)

// GucciBot (2026-11-10): verbose lines go to guccibot_fw.log only. In Geode's
// log too, a 9-input run wrote about 6,300 lines there, up to 1,500 a second
// (test pass 2026-11-10, bug 4); the run's end says how many went to the file.
static size_t g_fwFileOnlyLines = 0;
static std::string legendGroupName(std::string const& g);  // the legend's rows
#define FWLOG(...) do { if (m_verbose->inner()) { fwFileLog(fmt::format(__VA_ARGS__)); ++g_fwFileOnlyLines; } } while (0)
// A warning that comes once per restore or step, not once per run: the file
// only, counted like FWLOG. Rare ones (a death in the capture, a divergence)
// stay FWWARN, in both logs. Not important past the size cap: one run can
// write thousands (the per-restore [fw][statediff], about 650 KB a run), and
// they filled the room past the cap that keeps every run's [fw][finish] line.
#define FWFILEWARN(...) do { fwFileLog("WARN " + fmt::format(__VA_ARGS__)); ++g_fwFileOnlyLines; } while (0)


cocos2d::ccColor3B FrameWindowAnalyzer::colorForWindow(int window) {
    if (window <= 0) return {130, 130, 130};

    switch (window) {
        case 1:
            return {255, 60, 60};
        case 2:
            return {255, 140, 40};
        case 3:
            return {255, 205, 50};
        case 4:
            return {195, 230, 60};
        case 5:
        case 6:
            return {120, 225, 85};
        default:
            return {70, 215, 140};
    }
}

bool FrameWindowAnalyzer::capturing() const {
    return m_running && m_stageId == Stage::Capture;
}

float FrameWindowAnalyzer::progress() const {
    if (m_total == 0) return 0.0f;
    return static_cast<float>(m_index) / static_cast<float>(m_total);
}

static void logPlayerState(char const* tag, PlayerObject* p) {
    if (!p) return;
    auto it = p->m_holdingButtons.find(1);
    int const held =
        it == p->m_holdingButtons.end() ? -1 : (it->second ? 1 : 0);
    // Mirrored to the file, not just geode::log. This line carries speed,
    // and speed is what broke Congregation: the capture ran the player at
    // GD's default 0.9 instead of the level's start speed of 1.3, so it
    // diverged from frame 1. Diagnosing that needed the recorded path
    // sidecar because this line never reached guccibot_fw.log.
    {
        auto const st_ = fmt::format(
            "[fw][state] {} pos=({:.2f},{:.2f}) yvel={:.4f} held={} up={} grav={:.3f} "
            "ground={} g2={} g3={} g4={} dart={} side={} locked={} vehicle={:.2f} "
            "speed={:.3f}",
            tag, p->getPositionX(), p->getPositionY(), p->m_yVelocity, held,
            p->m_isUpsideDown, p->m_gravityMod, p->m_isOnGround, p->m_isOnGround2,
            p->m_isOnGround3, p->m_isOnGround4, p->m_isDart, p->m_isSideways,
            p->m_inputsLocked, p->m_vehicleSize, p->m_playerSpeed);
        // The file only (bug 4 of the 2026-11-10 test pass): one per restore
        // and per step.
        fwFileLog(st_);
        ++g_fwFileOnlyLines;
    }
}

static char gamemodeOf(PlayerObject* p) {
    if (!p) return '?';
    if (p->m_isRobot) return 'R';
    if (p->m_isSpider) return 'S';
    if (p->m_isSwing) return 'W';
    if (p->m_isDart) return 'V';
    if (p->m_isBird) return 'U';
    if (p->m_isBall) return 'B';
    if (p->m_isShip) return 'H';
    return 'C';
}

bool FrameWindowAnalyzer::isSetupMode(char gamemode) {
    return gamemode == 'H' || gamemode == 'W';
}

// GucciBot (2026-10-23): wave and robot only. A UFO doesn't hold: a held
// button gives it nothing past the first boost, so its windows were getting a
// ^ they didn't earn (anticroom's antics-counter beta.7 changelog: "Include
// Hold Modes no longer marks UFO inputs").
bool FrameWindowAnalyzer::isHoldMode(char gamemode) {
    return gamemode == 'V' || gamemode == 'R';
}

bool FrameWindowAnalyzer::setupVarying(FrameWindowMark const& mk) const {
    if (isSetupMode(mk.gamemode)) return true;
    return m_setupHoldModes->inner() && isHoldMode(mk.gamemode);
}

static bool namedColor(char code, cocos2d::ccColor3B& out) {
    switch (code) {
        case 'r': out = {255, 0, 0}; return true;
        case 'g': out = {0, 255, 0}; return true;
        case 'b': out = {0, 0, 255}; return true;
        case 'y': out = {255, 255, 0}; return true;
        case 'o': out = {255, 128, 0}; return true;
        case 'p': out = {255, 0, 255}; return true;
        case 'l': out = {96, 171, 239}; return true;
        case 'a': out = {150, 50, 255}; return true;
        case 'd': out = {255, 150, 255}; return true;
        case 'j': out = {50, 255, 192}; return true;
        case 's': out = {255, 220, 65}; return true;
        case 'c': out = {0, 255, 255}; return true;
        default: return false;
    }
}

std::vector<std::pair<std::string, cocos2d::ccColor3B>>
FrameWindowAnalyzer::parseColored(std::string const& text) {
    std::vector<std::pair<std::string, cocos2d::ccColor3B>> runs;
    std::vector<cocos2d::ccColor3B> stack{{255, 255, 255}};
    std::string cur;

    auto flush = [&]() {
        if (!cur.empty()) {
            runs.emplace_back(cur, stack.back());
            cur.clear();
        }
    };

    for (size_t i = 0; i < text.size();) {
        if (text[i] != '<') {
            cur += text[i++];
            continue;
        }
        size_t const close = text.find('>', i);
        if (close == std::string::npos) {
            cur += text[i++];
            continue;
        }
        std::string const tag = text.substr(i + 1, close - i - 1);

        if (tag == "/c") {
            flush();
            if (stack.size() > 1) stack.pop_back();
            i = close + 1;
            continue;
        }
        if (tag.size() >= 2 && tag[0] == 'c') {
            std::string body = tag.substr(1);
            if (!body.empty() && body[0] == '#') body.erase(body.begin());

            cocos2d::ccColor3B col{255, 255, 255};
            bool ok = false;
            if (body.size() == 1) {
                ok = namedColor(body[0], col);
            } else if (body.size() == 6 &&
                       body.find_first_not_of("0123456789abcdefABCDEF") ==
                           std::string::npos) {
                unsigned const v =
                    static_cast<unsigned>(std::stoul(body, nullptr, 16));
                col = {static_cast<GLubyte>((v >> 16) & 0xFF),
                       static_cast<GLubyte>((v >> 8) & 0xFF),
                       static_cast<GLubyte>(v & 0xFF)};
                ok = true;
            }
            if (ok) {
                flush();
                stack.push_back(col);
                i = close + 1;
                continue;
            }
        }
        cur += text[i++];
    }

    flush();
    return runs;
}

FrameWindowTier const* FrameWindowAnalyzer::visibleTierFor(
    FrameWindowMark const& mk) const {
    // GucciBot (2026-10-23): the number the marker prints, picked the way
    // displayWindow() picks its whole count, for a band with decimal edges.
    double value = mk.window;
    if (mk.dependent > 0.f)
        value = mk.dependent;
    else if (mk.subframe > 0.f && !(mk.cbf && m_cbfWholeMarkers->inner()))
        value = mk.subframe;
    auto const* tier = this->tierForValue(this->displayWindow(mk), value);
    return tier && tier->showInHud ? tier : nullptr;
}

FrameWindowTier const* FrameWindowAnalyzer::displayTierFor(
    FrameWindowMark const& mk) const {
    if (gucci::defaultlook::on())
        return gucci::defaultlook::bandFor(this->displayWindow(mk));
    return this->visibleTierFor(mk);
}

std::vector<FrameWindowTier> const& FrameWindowAnalyzer::hudBands() const {
    return gucci::defaultlook::on() ? gucci::defaultlook::bands()
                                    : SLSettings::get()->frameWindow.tiers;
}

FrameWindowTier const* FrameWindowAnalyzer::tierForFrames(float frames) const {
    if (!(frames > 0.f)) return nullptr;
    return this->tierForValue(static_cast<int>(std::floor(frames)), frames);
}

void FrameWindowAnalyzer::splitSlots(int64_t slots, int& tickShift,
                                     double& fraction) const {
    int64_t const per = std::max<int64_t>(1, m_fine);
    if (per <= 1) {
        tickShift = slots;
        fraction = 0.0;
        return;
    }

    tickShift = static_cast<int>(
        (slots >= 0 ? slots : slots - (per - 1)) / per);
    fraction = static_cast<double>(slots - tickShift * per) /
               static_cast<double>(per);
}

int64_t FrameWindowAnalyzer::placeSubtick(size_t k, int64_t slots,
                                          int64_t ticks) {
    double const per = static_cast<double>(std::max<int64_t>(1, m_fine));
    this->placeAt(k, static_cast<double>(m_originalFrames[k]) +
                         static_cast<double>(ticks) + m_originalOffsets[k] +
                         static_cast<double>(slots) / per);
    return static_cast<int64_t>(
        Bot::get()->replaySystem().m_actionAtom.m_actions[k].m_frame);
}

void FrameWindowAnalyzer::restoreOffsets() {
    auto& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    if (actions.size() != m_originalOffsets.size()) return;
    for (size_t k = 0; k < actions.size(); k++)
        scbf::setOffset(actions[k], m_originalOffsets[k]);
}

// GucciBot (2026-11-15): saving the macro mid-run wrote the inputs where the
// run had them for a test: the one it was measuring moved, and with Retime
// every later input of that player too.
bool FrameWindowAnalyzer::unshiftedTiming(std::vector<slc::Action>& actions) const {
    if (!m_running || actions.size() != m_originalFrames.size() ||
        actions.size() != m_originalOffsets.size())
        return false;
    // (While the middle path is looked for, m_originalFrames holds the path so
    // far.)
    auto const& frames = m_mid.on ? m_mid.original : m_originalFrames;
    if (frames.size() != actions.size()) return false;
    for (size_t k = 0; k < actions.size(); k++) {
        actions[k].m_frame = frames[k];
        scbf::setOffset(actions[k], m_originalOffsets[k]);
    }
    return true;
}

static bool isDashOrb(GameObjectType type) {
    return type == GameObjectType::DashRing ||
           type == GameObjectType::GravityDashRing;
}

static bool isNonDashOrb(GameObjectType type) {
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
            return true;
        default:
            return false;
    }
}

static void classifyOrbs(PlayerObject* player, bool& outDash, bool& outNonDash) {
    outDash = false;
    outNonDash = false;
    if (!player || !player->m_touchingRings) return;
    for (auto* obj : CCArrayExt<GameObject*>(player->m_touchingRings)) {
        if (!obj) continue;
        if (isDashOrb(obj->m_objectType))
            outDash = true;
        else if (isNonDashOrb(obj->m_objectType))
            outNonDash = true;
    }
}

static bool isMeasurableInput(slc::Action const& action) {
    using Type = slc::ActionType;
    switch (action.m_type) {
        case Type::Jump:
        case Type::Left:
        case Type::Right:
            return true;
        default:
            return false;
    }
}

// GucciBot (2026-10-23, issue #27): the player an input moves when it is
// played (GucciReplaySystem::flagMovesPlayer2). In a 2-player level that isn't
// a platformer the stored flag names it, whatever "Flip 2-Player Controls" is
// set to: the flag is the button side XOR the setting at record time
// (addInputToReplay), playback queues it XOR the setting now, and GD flips a
// side by the setting again on the way to a player. In a platformer GD
// doesn't flip, so the side played, playerFlipped(flag), is the player. In a
// 1-player level the flag says nothing about the player: a click moves player
// 1, and player 2 with it while the two are in a dual. A macro recorded with
// Flip 2-Player Controls on stores every input of a 1-player level as player 2
// (some imports do too); the capture read player 2 for those, so their
// markers stood on player 2 in a dual and nowhere after it.
static bool movesPlayer2(PlayLayer* pl, bool flag) {
    return Bot::get()->replaySystem().flagMovesPlayer2(pl, flag);
}

// GucciBot (2026-10-23, issue #27): where a player was on a frame, for a
// marker. This attempt's trail first (Silicate's trail buffer: every tick
// while Macro Buffing's trail is on, player 2 only in a dual), then the macro
// path (the players' level positions, kept with the macro; it can be out of
// date once the inputs are edited). Nothing when neither has it, which for
// player 2 means it wasn't in a dual there.
struct MarkerSpot {
    cocos2d::CCPoint at;
    char const* from;
};
static std::optional<MarkerSpot> markerSpot(uint32_t frame, bool player2) {
    auto const& trail = Bot::get()->trailBuffer().stream(player2 ? 1 : 0);
    auto const it = std::upper_bound(
        trail.begin(), trail.end(), frame,
        [](uint32_t f, tbuf::Sample const& s) { return f < s.frame; });
    if (it != trail.begin()) {
        auto const& s = *(it - 1);
        if (frame - s.frame <= 1)
            return MarkerSpot{{(s.rect.minX + s.rect.maxX) * 0.5f,
                               (s.rect.minY + s.rect.maxY) * 0.5f},
                              "trail"};
    }
    auto const& path = gucci::GucciEngine::get()->replay.m_pathSamples;
    if (frame < path.size()) {
        auto const& ps = path[frame];
        if (!player2 && (ps.p1x != 0.f || ps.p1y != 0.f))
            return MarkerSpot{{ps.p1x, ps.p1y}, "path"};
        if (player2 && ps.hasP2 && (ps.p2x != 0.f || ps.p2y != 0.f))
            return MarkerSpot{{ps.p2x, ps.p2y}, "path"};
    }
    return std::nullopt;
}

// GucciBot (2026-11-10): Ship Steering's recorded line (steer.hpp): each
// player's position, y-velocity, button-1 hold and mode on this frame of the
// capture pass. The capture steps one tick per update, so every frame is here.
void FrameWindowAnalyzer::recordLine(PlayLayer* pl, uint32_t frame) {
    for (int i = 0; i < 2; i++) {
        auto* p = i ? pl->m_player2 : pl->m_player1;
        auto& line = m_line[i];
        if (!p) continue;
        if (line.size() <= frame) line.resize(frame + 1);
        auto const held = p->m_holdingButtons.find(1);
        bool const hold = held != p->m_holdingButtons.end() && held->second;
        // Riding the floor (or the ceiling upside down): GD's m_isOnGround
        // alone stays set through a lot of ship flight on KOCMOC (the trace
        // reads ground=1 with the y-velocity changing every tick), so only
        // with no y-velocity.
        bool const ground = p->m_isOnGround && p->m_yVelocity == 0.0;
        uint8_t flags = gucci::steer::kValid;
        if (hold) flags |= gucci::steer::kHold;
        if (p->m_isShip) flags |= gucci::steer::kShip;
        if (p->m_isUpsideDown) flags |= gucci::steer::kUpside;
        if (p->m_vehicleSize != 1.f) flags |= gucci::steer::kMini;
        if (ground) flags |= gucci::steer::kGround;
        if (!p->m_isDead && !pl->m_playerDied) flags |= gucci::steer::kAlive;
        line[frame] = {p->getPositionX(), p->getPositionY(),
                       static_cast<float>(p->m_yVelocity), flags};
    }
}

FrameWindowAnalyzer::StepResult FrameWindowAnalyzer::stepToward(PlayLayer* pl,
                                                               uint32_t until) {
    auto& updater = Bot::get()->updater();

    if (m_stageId == Stage::Probe && updater.getFrame() > until)
        FWWARN(
            "[fw] leg target {} behind frame {}, judged on a short run",
            until, updater.getFrame());

    uint32_t guard = 0;
    m_trackingPath = m_stageId == Stage::Capture ||
                     (!m_pathDiverged && m_phase == Phase::Nominal &&
                      m_shift == 0);
    while (updater.getFrame() < until) {
        if (m_probeDied || pl->m_playerDied) {
            if (m_noclip) {
                if (m_stageId == Stage::Capture)
                    this->noteCaptureDeath(updater.getFrame());
                m_probeDied = false;
                pl->m_playerDied = false;
            } else {
                if (!m_probeDied)
                    FWLOG(
                        "[fw][death] m_playerDied set without a destroyPlayer "
                        "call (stage={} frame={})",
                        m_stage, updater.getFrame());
                return StepResult::Died;
            }
        }
        if (++guard > MAX_STEPS_PER_LEG) {
            FWWARN("[fw] leg {} stuck after {} steps (frame {}/{})",
                      m_legCounter, guard, updater.getFrame(), until);
            return StepResult::Reached;
        }

        bool const logHold = m_stageId == Stage::Probe && guard <= 2;
        int holdBefore = -1;
        if (logHold && pl->m_player1) {
            auto it = pl->m_player1->m_holdingButtons.find(1);
            holdBefore =
                it == pl->m_player1->m_holdingButtons.end() ? -1
                                                            : (it->second ? 1 : 0);
        }

        int batch = 1;
        if (m_stageId != Stage::Capture && !m_trackingPath) {
            batch = this->stepBatch();
            batch = static_cast<int>(
                std::min<uint32_t>(batch, until - updater.getFrame()));

            if (auto const& next =
                    Bot::get()->replaySystem().getCurrentQueuedInput();
                next.has_value()) {
                int64_t room = static_cast<int64_t>(next->m_frame) -
                               static_cast<int64_t>(updater.getFrame());
                // GucciBot (2026-12-22): a restart the macro makes comes
                // before the tick it's on (playOwnRestart), so the batch ends
                // there, and the leg goes on from it as the capture did.
                if (room > 1 && Bot::get()->replaySystem().ownRestartAt(
                                    next->m_frame))
                    room--;
                if (room > 0)
                    batch = static_cast<int>(
                        std::min<int64_t>(batch, room));
            }

            batch = std::max(1, batch);
        }

        // GucciBot (2026-11-10): Ship Steering. Batches stop at react - 1,
        // then one tick per update, each decided before it is stepped (its
        // tap lands on the next frame, as a recorded input would), until the
        // leg hands back.
        if (m_steer.armed && m_steer.lost) return StepResult::Died;
        if (m_steer.armed && !m_steer.handedBack) {
            uint32_t const f = updater.getFrame();
            if (f + 1 >= m_steer.react) {
                batch = 1;
                this->steerDecide(pl);
                if (m_steer.lost) return StepResult::Died;
            } else {
                batch = std::max(1, std::min<int>(batch, static_cast<int>(m_steer.react - 1 - f)));
            }
        }

        auto const stepStart = Clock::now();
        m_tickRelease = {};
        updater.stepOnce();
        if (batch > 1) {
            updater.m_analysisBatch = batch;
            cocos2d::CCScheduler::get()->update(updater.getPhysicsDt() * batch);
            updater.m_analysisBatch = 0;
        } else {
            // GucciBot (2026-12-22): the next tick's own length: a TPS change
            // in the macro can make it longer than the one before.
            cocos2d::CCScheduler::get()->update(updater.nextTickDt());
        }
        m_stepNanos += std::chrono::duration_cast<std::chrono::nanoseconds>(
                           Clock::now() - stepStart)
                           .count();
        m_stepCount += batch;
        guard += batch - 1;

        cbf::Engine::get()->flushOrphaned();

        if (pl->m_player1) {
            uint32_t const cf = updater.getFrame();
            if (m_stageId == Stage::Capture) {
                if (m_capturePath.size() <= cf)
                    m_capturePath.resize(cf + 1,
                                         cocos2d::CCPoint(-1e9f, -1e9f));
                m_capturePath[cf] = pl->m_player1->getPosition();
                this->recordLine(pl, cf);
                this->checkCaptureAgainstTrail(pl, cf);
            } else if (m_phase == Phase::Nominal && m_shift == 0 &&
                       cf < m_capturePath.size() &&
                       m_capturePath[cf].x > -1e8f) {
                auto const np = pl->m_player1->getPosition();
                float const dx = np.x - m_capturePath[cf].x;
                float const dy = np.y - m_capturePath[cf].y;

                // Full trace of a nominal leg against the captured path, not
                // just the first frame that differs. A nominal leg replays the
                // macro at its own timing, so it is supposed to retrace the
                // capture exactly -- when it does not, the shape of the drift
                // says what kind of fault it is. A single step's worth
                // appearing at once means a lost or doubled physics step;
                // drift that grows every frame means a state difference.
                //
                // g_traceLastFrame catches the other half: if the frame
                // counter advances by anything other than 1 between steps, the
                // leg ran a different number of steps than the capture did,
                // which is invisible in position alone.
                int const advanced =
                    g_traceLastFrame == UINT32_MAX
                        ? batch
                        : static_cast<int>(cf) -
                              static_cast<int>(g_traceLastFrame);
                g_traceLastFrame = cf;

                FWLOG(
                    "[fw][trace] click {} frame={} adv={} leg=({:.3f},{:.3f}) "
                    "capture=({:.3f},{:.3f}) d=({:.4f},{:.4f}) yvel={:.4f} "
                    "ground={} hold={}",
                    m_index + 1, cf, advanced, np.x, np.y, m_capturePath[cf].x,
                    m_capturePath[cf].y, dx, dy, pl->m_player1->m_yVelocity,
                    pl->m_player1->m_isOnGround ? 1 : 0,
                    [&] {
                        auto it = pl->m_player1->m_holdingButtons.find(1);
                        return it == pl->m_player1->m_holdingButtons.end()
                                   ? -1
                                   : (it->second ? 1 : 0);
                    }());

                // GucciBot (2026-10-23): against the ticks this step asked
                // for, and not on a step a death cut short. Every rewind to
                // the checkpoint or to frame 0 read as a jump back (-12,
                // -230), and once a leg left the capture it steps in batches
                // and read as a jump of the batch (+35): 947 warnings in
                // Nigel's log and not one a real tick problem. (anticroom's
                // antics-counter beta.7 changelog: "Fixed false flags that
                // ticks were modified by other mods".)
                if (advanced != batch && !m_probeDied && !pl->m_playerDied)
                    FWWARN(
                        "[fw][trace] click {}: frame jumped {} -> {} ({} "
                        "frames for a step of {}) inside a leg -- the leg is "
                        "not stepping in step with the capture",
                        m_index + 1, cf - advanced, cf, advanced, batch);

                if (!m_pathDiverged && dx * dx + dy * dy > 0.0025f) {
                    m_pathDiverged = true;
                    FWWARN(
                        "[fw][diverge] click {} first differs at frame {}: "
                        "leg=({:.2f},{:.2f}) capture=({:.2f},{:.2f}) "
                        "d=({:.3f},{:.3f})",
                        m_index + 1, cf, np.x, np.y, m_capturePath[cf].x,
                        m_capturePath[cf].y, dx, dy);
                }
            }
        }

        if (logHold && pl->m_player1) {
            auto it = pl->m_player1->m_holdingButtons.find(1);
            int const holdAfter =
                it == pl->m_player1->m_holdingButtons.end() ? -1
                                                            : (it->second ? 1 : 0);
            FWLOG("[fw][hold] frame={} step={} hold {} -> {} yvel={:.3f}",
                  updater.getFrame(), guard, holdBefore, holdAfter,
                  pl->m_player1->m_yVelocity);
            logPlayerState("after-step", pl->m_player1);
        }

        if (m_stageId == Stage::Capture) {
            uint32_t const now = updater.getFrame();
            while (m_index < m_samples.size() &&
                   m_samples[m_index].frame <= now) {
                auto& s = m_samples[m_index];
                // GucciBot (2026-10-23, issue #27): the player the input
                // moves, not the flag's (movesPlayer2), so the spot, the
                // gamemode the release filter reads and the orbs are its.
                auto* sp = movesPlayer2(pl, s.player2) ? pl->m_player2
                                                       : pl->m_player1;
                if (sp) {
                    s.position = sp->getPosition();
                    s.gamemode = gamemodeOf(sp);
                    if (!s.release) classifyOrbs(sp, s.orbDash, s.orbNonDash);
                    // GucciBot (2026-12-22): all of this is read once the
                    // tick is over, and so is a dash this release ended. So
                    // that was noted as GD took the release (noteRelease),
                    // from the side playback queued it on.
                    if (s.release && s.type == slc::ActionType::Jump) {
                        bool const side2 =
                            Bot::get()->replaySystem().playerFlipped(s.player2);
                        s.endsDash = m_tickRelease[side2 ? 1 : 0] == 2;
                    }
                    FWLOG(
                        "[fw][capture] sample {}/{} frame={} now={} p{} {} "
                        "gm={} pos=({:.1f},{:.1f}) orbD={} orbN={} endsDash={}",
                        m_index + 1, m_samples.size(), s.frame, now,
                        s.player2 ? 2 : 1, s.release ? "release" : "press",
                        s.gamemode, s.position.x, s.position.y, s.orbDash,
                        s.orbNonDash, s.endsDash);
                } else {
                    FWLOG(
                        "[fw][capture] sample {}/{} frame={} NO PLAYER OBJECT "
                        "(p{})",
                        m_index + 1, m_samples.size(), s.frame,
                        s.player2 ? 2 : 1);
                }
                m_index++;
            }

            if (now - m_captureHeartbeat >= 500) {
                m_captureHeartbeat = now;
                FWLOG("[fw][capture] frame={} captured={}/{} dead={}", now,
                      m_index, m_samples.size(), pl->m_playerDied);
            }
        }

        if ((guard & 0x1F) == 0 && Clock::now() >= g_deadline) {
            return StepResult::OutOfBudget;
        }
    }

    if (m_noclip) {
        m_probeDied = false;
        pl->m_playerDied = false;
        return StepResult::Reached;
    }
    return (m_probeDied || pl->m_playerDied) ? StepResult::Died
                                             : StepResult::Reached;
}
bool FrameWindowAnalyzer::onSuppressedDeath(cocos2d::CCNode* player,
                                            cocos2d::CCNode* killer) {
    if (m_trip.active) {
        m_trip.died = true;
        return true;
    }
    if (!m_running) return false;

    // GucciBot: once GD has started its end-of-level animation the level is
    // beaten, and real play can't die from there. The animation still drags
    // the player's sprite toward the end, and through any hazard on the way,
    // which arrived here as a death: on VSC the capture "died" 215 frames
    // after the end and the whole run was reported as failed. Swallowed, not
    // counted. (Every restore goes through resetLevel, which clears the flag.)
    if (auto* pl = PlayLayer::get(); pl && pl->m_levelEndAnimationStarted)
        return true;

    if (!m_probeDied) {
        auto& updater = Bot::get()->updater();
        auto* obj = typeinfo_cast<GameObject*>(killer);
        auto* p = typeinfo_cast<PlayerObject*>(player);

        char const* source = "arg";
        if (!obj && p && p->m_collidedObject) {
            obj = p->m_collidedObject;
            source = "collided";
        }

        m_lastKillerId = obj ? obj->m_objectID : -1;
        m_lastKillerPos = obj ? obj->getPosition()
                         : killer ? killer->getPosition()
                                  : cocos2d::CCPoint{};

        FWLOG(
            "[fw][death] stage={} frame={} killer=id:{} type:{} pos=({:.1f},"
            "{:.1f}) via={} sides=[T{} B{} L{} R{}] slope={} player=({:.1f},"
            "{:.1f}) gm={} yvel={:.3f} ground={}",
            m_stage, updater.getFrame(), m_lastKillerId,
            obj ? static_cast<int>(obj->m_objectType) : -1, m_lastKillerPos.x,
            m_lastKillerPos.y, source, p ? p->m_lastCollisionTop : -1,
            p ? p->m_lastCollisionBottom : -1, p ? p->m_lastCollisionLeft : -1,
            p ? p->m_lastCollisionRight : -1, p ? p->m_isOnSlope : false,
            p ? p->getPositionX() : -1.f, p ? p->getPositionY() : -1.f,
            p ? gamemodeOf(p) : '?', p ? p->m_yVelocity : 0.0,
            p ? p->m_isOnGround : false);
    }

    // GucciBot (2026-10-23): where a test run died, for the Leg Trail's X.
    if (m_legOpen && !m_probeDied)
        this->noteTrailDeath(typeinfo_cast<PlayerObject*>(player));
    if (!m_probeDied)
        this->noteHit(killer, typeinfo_cast<PlayerObject*>(player));

    m_probeDied = true;
    return true;
}

// GucciBot (2026-12-27): what a click hits just past its window, for visual
// difficulty (visual/total.hpp). A shift can take several legs: what it hits
// is what its first one died on, and nothing if a later one lives. On each side
// the dead shift nearest the macro's own timing stays.
void FrameWindowAnalyzer::noteHit(cocos2d::CCNode* killer, PlayerObject* player) {
    if (!m_testActive || m_entryActive || m_shift == 0 || m_legHit.tick) return;
    auto* object = typeinfo_cast<GameObject*>(killer);
    if (!object && player) object = player->m_collidedObject;
    m_legHit.tick = std::max<uint32_t>(Bot::get()->updater().getFrame(), 1);
    if (!object) return;
    m_legHit.uid = object->m_uniqueID;
    m_legHit.side = gucci::visual::eyes::sideHit(object, player);
}

void FrameWindowAnalyzer::keepHit(bool survived) {
    auto const hit = std::exchange(m_legHit, {});
    if (survived || m_entryActive || m_shift == 0 || !hit.tick) return;
    size_t const end = m_shift < 0 ? 0 : 1;
    double const off = std::abs(static_cast<double>(m_shift)) / static_cast<double>(m_fine);
    if (off >= m_hitOff[end]) return;
    m_hitOff[end] = off;
    m_hits[end] = hit;
}

bool FrameWindowAnalyzer::hitsKnown() const {
    return std::all_of(m_results.begin(), m_results.end(),
                       [](FrameWindowMark const& mk) { return mk.hitsKnown || mk.manual; });
}

void FrameWindowAnalyzer::notePress(uint32_t frame, bool player2,
                                    bool splittable, bool onGround,
                                    double yVelocity) {
    if (!m_running || !m_testActive) return;
    if (frame != m_legPressFrame) return;
    if (m_index >= m_samples.size()) return;
    if (player2 != m_samples[m_index].player2) return;

    m_legPressSeen = true;
    m_legPressBuffered = !splittable;
    m_legPressOnGround = onGround;
    m_legPressYVel = yVelocity;
}

// GucciBot (2026-12-22): the first release of a side on a tick is the one that
// can have a window. A second one ends a click that began on this very tick,
// and such a release is folded into its click (foldSwiftClicks).
void FrameWindowAnalyzer::noteRelease(bool side2, bool endedDash) {
    auto& note = m_tickRelease[side2 ? 1 : 0];
    if (note == 0) note = endedDash ? 2 : 1;
}

void FrameWindowAnalyzer::releaseCheckpoint() {
    if (m_cpObject) {
        m_cpObject->release();
        m_cpObject = nullptr;
    }
    m_haveCheckpoint = false;
}

bool FrameWindowAnalyzer::collectSamples() {
    auto& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;

    m_samples.clear();
    m_originalFrames.clear();
    m_originalFrames.reserve(actions.size());
    m_originalOffsets.clear();
    m_originalOffsets.reserve(actions.size());
    for (auto const& a : actions) {
        m_originalFrames.push_back(static_cast<uint32_t>(a.m_frame));
        m_originalOffsets.push_back(scbf::offsetOf(a));
    }
    m_subtickMacro = scbf::hasOffsets(actions);
    // GucciBot (2026-11-16): the pairs are found with no same-tick click in
    // place (pairedReleaseFor reads it), as Continue's count finds them.
    m_tickLead.clear();
    m_tickLast.clear();
    // GucciBot (2026-10-23): the 2-player fixes in a 1-player level: a click
    // stored under both flags on one tick is one sample, its first half's.
    this->pairDualClicks();
    // GucciBot (2026-11-16): a tick's presses of one player are one click.
    this->groupTickPresses();

    for (size_t i = 0; i < actions.size(); i++) {
        if (!isMeasurableInput(actions[i])) continue;
        if (size_t const partner = this->partnerOf(i);
            partner != NO_INDEX && partner < i)
            continue;
        Sample s;
        s.frame = static_cast<uint32_t>(actions[i].m_frame);
        s.player2 = actions[i].m_player2;
        s.release = !actions[i].m_holding;
        s.type = actions[i].m_type;
        s.actionIndex = i;
        m_samples.push_back(s);
    }

    std::stable_sort(m_samples.begin(), m_samples.end(),
                     [](Sample const& a, Sample const& b) {
                         return a.frame < b.frame;
                     });

    return !m_samples.empty();
}

void FrameWindowAnalyzer::foldSwiftClicks() {
    std::vector<Sample> kept;
    kept.reserve(m_samples.size());

    int folded = 0;
    int tickFolded = 0;
    for (size_t i = 0; i < m_samples.size(); i++) {
        auto const& s = m_samples[i];
        // GucciBot (2026-11-16): the rest of a same-tick click goes with its
        // first press (groupTickPresses), so it has no window of its own.
        if (this->tickLeadOf(s.actionIndex) != NO_INDEX) {
            tickFolded++;
            continue;
        }
        if (s.release) {
            bool sameFramePress = false;
            for (size_t j = i; j-- > 0;) {
                if (m_samples[j].frame != s.frame) break;
                if (!m_samples[j].release &&
                    m_samples[j].player2 == s.player2 &&
                    m_samples[j].type == s.type) {
                    sameFramePress = true;
                    break;
                }
            }
            if (sameFramePress) {
                folded++;
                continue;
            }
        }
        kept.push_back(s);
    }

    FWLOG("[fw][samples] swift-click fold: {} -> {} ({} folded)",
          m_samples.size(), kept.size(), folded);
    if (tickFolded > 0)
        FWLOG("[fw][samples] same-tick click fold: {} input(s) go with their tick's first press", tickFolded);
    m_filtered += folded + tickFolded;

    m_samples.swap(kept);
}

void FrameWindowAnalyzer::applyOrbAwareSkip() {
    // GucciBot (2026-12-22): the rules are in release_rules.hpp now, with one
    // of their own for a release that ends a dash orb's dash.
    gucci::releases::Switches const on{
        .dash = m_testDashReleases->inner(),
        .ship = m_testShipReleases->inner(),
        .all = m_testAllReleases->inner(),
        .orbSkip = m_orbAwareReleaseSkip->inner(),
    };

    std::vector<Sample> kept;
    kept.reserve(m_samples.size());

    bool lastOrbNonDash[2] = {false, false};
    int dashEnds = 0;

    for (auto const& s : m_samples) {
        int const p = s.player2 ? 1 : 0;

        if (!s.release) {
            lastOrbNonDash[p] = s.orbNonDash && !s.orbDash;
            kept.push_back(s);
            continue;
        }

        if (s.endsDash) dashEnds++;
        if (gucci::releases::measured(s.gamemode, s.endsDash,
                                      lastOrbNonDash[p], on))
            kept.push_back(s);
    }

    FWLOG("[fw][samples] release filter: {} -> {} (ship={} all={} orbSkip={} "
          "dash={}, {} release(s) end a dash orb)",
          m_samples.size(), kept.size(), on.ship, on.all, on.orbSkip, on.dash,
          dashEnds);
    m_filtered += static_cast<int>(m_samples.size() - kept.size());

    m_samples.swap(kept);
}

size_t FrameWindowAnalyzer::nextSampleFor(size_t idx) const {
    for (size_t i = idx + 1; i < m_samples.size(); i++)
        if (m_samples[i].player2 == m_samples[idx].player2) return i;
    return NO_INDEX;
}

// The ticks it has played, in level time, over the time they took.
double FrameWindowAnalyzer::speed() const {
    double const wall = std::chrono::duration<double>(Clock::now() - m_runStart).count();
    if (!m_running || wall < 1.0 || m_baseTps <= 0.0) return 0.0;
    return static_cast<double>(m_stepCount) / m_baseTps / wall;
}

std::string FrameWindowAnalyzer::statusLine() const {
    double const x = this->speed();
    return x >= 1.5 ? fmt::format("{} ({:.0f}x speed)", m_status, x) : m_status;
}

size_t FrameWindowAnalyzer::prevSampleFor(size_t idx) const {
    for (size_t i = idx; i-- > 0;)
        if (m_samples[i].player2 == m_samples[idx].player2) return i;
    return NO_INDEX;
}

size_t FrameWindowAnalyzer::prevActionFor(size_t ai, bool player2) const {
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    for (size_t k = ai; k-- > 0;)
        if (k < actions.size() && isMeasurableInput(actions[k]) &&
            actions[k].m_player2 == player2)
            return k;
    return NO_INDEX;
}

size_t FrameWindowAnalyzer::pairedReleaseFor(size_t ai, bool tickGroups) const {
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    if (ai >= actions.size() || !actions[ai].m_holding) return NO_INDEX;
    // GucciBot (2026-11-16): a same-tick click's release (groupTickPresses) is
    // its last press's, or its last action when that is a release on the tick.
    // `tickGroups` false: the press's own next release, as before them (the
    // pairs, dualPartners, are found that way).
    size_t from = ai;
    if (size_t const last = tickGroups ? this->tickLastOf(ai) : ai;
        last != ai && last < actions.size()) {
        if (!actions[last].m_holding) return last;
        from = last;
    }
    for (size_t k = from + 1; k < actions.size(); k++) {
        if (!isMeasurableInput(actions[k])) continue;
        if (actions[k].m_player2 != actions[ai].m_player2) continue;
        if (actions[k].m_type != actions[ai].m_type) continue;
        return actions[k].m_holding ? NO_INDEX : k;
    }
    return NO_INDEX;
}

size_t FrameWindowAnalyzer::nextActionFor(size_t ai, bool player2) const {
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    for (size_t k = ai + 1; k < actions.size(); k++)
        if (isMeasurableInput(actions[k]) && actions[k].m_player2 == player2)
            return k;
    return NO_INDEX;
}

long FrameWindowAnalyzer::negRoom(size_t idx) const {
    for (size_t i = idx; i-- > 0;) {
        if (m_samples[i].player2 == m_samples[idx].player2 &&
            m_samples[i].type == m_samples[idx].type) {
            return static_cast<long>(m_samples[idx].frame) -
                   static_cast<long>(m_samples[i].frame) - 1;
        }
    }
    return static_cast<long>(m_samples[idx].frame);
}

long FrameWindowAnalyzer::posRoom(size_t idx) const {
    for (size_t i = idx + 1; i < m_samples.size(); i++) {
        if (m_samples[i].player2 == m_samples[idx].player2 &&
            m_samples[i].type == m_samples[idx].type) {
            return static_cast<long>(m_samples[i].frame) -
                   static_cast<long>(m_samples[idx].frame) - 1;
        }
    }
    return static_cast<long>(m_sweep);
}

// GucciBot (2026-10-23): one rule for how far a test leg runs, which was five
// copies (beginShift, beginSetupLeg, beginRecovery, launchDependentLeg and
// launchSuggestLeg): from an input placed at `from` to Slack frames before the
// next measurable input after action `afterAi`, either player's (the same
// player's with the 2-player fixes in a 2-player level), other than `skip`
// (the input's own release, for the legs that pass over it), and at least
// MIN_HORIZON, at most the horizon. Read off the actions as the leg has placed
// them.
//
// `pastNext` is Check Past Next Input (anticroom's antics-counter beta.7
// changelog): the leg runs on past that input, and its own release, to Slack
// frames before the one after it, or as far as with no next input when
// nothing comes after it - and never shorter than without.
int64_t FrameWindowAnalyzer::legReach(size_t afterAi, int64_t from,
                                      size_t skip, bool pastNext) const {
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    // GucciBot (2026-10-23): the 2-player fixes (anticroom's antics-counter
    // beta.4 and beta.6 changelogs; no source). In a 2-player level with them
    // on, the next input is the same player's own (movesWith): the other
    // player's clicks play at their recorded timing then, and a test that
    // ended at them stopped short wherever the other player clicked, which in
    // a 2-player macro is all the time. Otherwise either player's, as before.
    bool const p2 = afterAi < actions.size() && actions[afterAi].m_player2;
    // GucciBot (2026-10-23): the other half of a pair (pairDualClicks) is the
    // same click, not the next input, and so is its release's other half when
    // the release is passed over. Never true without pairs.
    auto const partOf = [&](size_t k, size_t click, size_t rel) {
        return k == this->partnerOf(click) || k == this->partnerOf(rel);
    };
    // The first measurable input after action `after`, other than `skip` and
    // `also`.
    auto const nextInput = [&](size_t after, size_t also) {
        for (size_t k = after + 1; k < actions.size(); k++)
            if (k != skip && k != also && isMeasurableInput(actions[k]) &&
                this->movesWith(k, p2) && !partOf(k, afterAi, skip) &&
                !partOf(k, after, also) &&
                // GucciBot (2026-11-16): nor the rest of a same-tick click
                // (groupTickPresses), nor those actions' other halves
                // (pairDualClicks), which go with them. Never true without one.
                !this->inClickTick(k, afterAi) && !this->inClickTick(k, after))
                return k;
        return NO_INDEX;
    };
    int64_t gap = static_cast<int64_t>(m_horizon);
    if (size_t const next = nextInput(afterAi, NO_INDEX); next != NO_INDEX) {
        gap = static_cast<int64_t>(actions[next].m_frame) - from;
        if (pastNext) {
            size_t const beyond = nextInput(next, this->pairedReleaseFor(next));
            gap = std::max<int64_t>(
                gap, beyond == NO_INDEX
                         ? static_cast<int64_t>(m_horizon)
                         : static_cast<int64_t>(actions[beyond].m_frame) - from);
        }
    }
    // GucciBot (2026-11-09): one tick less, so a leg ends where anticroom's
    // own ends for the same input. anticroom's analyzer runs in Silicate, which labels
    // an input with the frame it is applied at; GucciBot labels it one higher
    // (CLAUDE.md section 4; an analyzer run looks inputs up at frame + 1,
    // hook_gjbasegamelayer.cpp). Every caller ends its leg at `from + reach`
    // with `from` a GucciBot label, so without this each leg ran one physics
    // tick further than anticroom's for the same Slack, MIN_HORIZON and Horizon.
    // Antic's Counter vs Calculate on KOCMOC (2026-11-09): 21 inputs were one
    // or two frames narrower here; the sampled legs died in that extra tick,
    // and with this, a full run matched the counter on 395 of 400 (the rest:
    // 8496, where Calculate is right, and four sub-tick edges). Nigel's call,
    // 2026-11-09: match anticroom.
    return std::clamp<int64_t>(std::max<int64_t>(gap - m_slack_, 0),
                               MIN_HORIZON, static_cast<int64_t>(m_horizon)) -
           1;
}

// GucciBot (2026-10-23): the 2-player fixes (anticroom's antics-counter beta.6
// changelog, "Fixed inputs getting skipped while counting 2-player macros"; no
// source). The replay plays the actions in frame order while this run counts
// by player (GucciReplaySystem::m_dispatchOrder); this puts the order right
// for the frames the actions stand at now, with its cursor after the current
// frame. Called after every placement of a leg - a restore's onReset seats the
// cursor before the leg has moved anything - and after every put-back. Without
// the 2-player fixes in a 2-player level it does nothing, and the replay hands
// actions out in the macro's own order, as before.
// GucciBot (2026-12-22): and for a macro with TPS changes (2026-12-28: or
// changes of a player's hitbox; dispatchesByFrame).
void FrameWindowAnalyzer::syncDispatch(bool legStarts) {
    if (!this->dispatchesByFrame()) return;
    auto& rs = Bot::get()->replaySystem();
    uint32_t const frame = Bot::get()->updater().getFrame();
    rs.seatDispatchOrder(frame);
    if (legStarts) {
        m_dispatchLegFrom = frame;
        m_dispatchLegStart = rs.m_dispatchCursor;
        // An action the leg placed on or before the frame it starts from,
        // where the macro has it after: seated as handed out, so it never
        // plays (it would have been played before the restore). Counted as
        // due, so checkLegDispatch reports it.
        auto const& actions = rs.m_actionAtom.m_actions;
        size_t behind = 0;
        for (size_t k = 0; k < actions.size() && k < m_originalFrames.size(); k++)
            if (m_originalFrames[k] > frame && actions[k].m_frame <= frame) behind++;
        m_dispatchLegBehind = behind;
        m_dispatchLegArmed = true;
    }
}

// GucciBot (2026-10-23): proof that a test leg skipped nothing: every action
// due after the frame it started from, up to the frame it ended on, was handed
// out, and the leg put none of the macro's later actions on or before that
// frame, where they can't play. A line per leg in the verbose log, and a
// warning when one wasn't.
void FrameWindowAnalyzer::checkLegDispatch() {
    if (!m_dispatchLegArmed) return;
    m_dispatchLegArmed = false;
    auto& rs = Bot::get()->replaySystem();
    if (!rs.dispatchByOrder()) return;
    uint32_t const to = Bot::get()->updater().getFrame();
    int64_t const start = static_cast<int64_t>(m_dispatchLegStart);
    int64_t const behind = static_cast<int64_t>(m_dispatchLegBehind);
    int64_t const due = static_cast<int64_t>(rs.dispatchDueBy(to)) - start + behind;
    int64_t const played = static_cast<int64_t>(rs.m_dispatchCursor) - start;
    FWLOG("[fw][dispatch] leg {}: {} of {} macro action(s) due after frame {} up to "
          "{} played",
          m_legCounter, played, due, m_dispatchLegFrom, to);
    if (played != due)
        FWWARN(
            "[fw][dispatch] leg {} (click {}): {} of the {} macro action(s) due "
            "after frame {} up to {} played ({} of them placed on or before frame "
            "{}, where this test can't play them), so this test didn't play the "
            "macro as placed",
            m_legCounter, m_index + 1, played, due, m_dispatchLegFrom, to, behind,
            m_dispatchLegFrom);
}

// GucciBot (2026-10-23): the 2-player fixes (anticroom's antics-counter beta.4
// changelog, "when both players clicked on the same tick, the windows were
// counted together like a normal dual"; no source). A CBF split armed for the
// input under test takes only its own player's input in a 2-player level: the
// flag un-flipped, as playback un-flips it. The other player's click on the
// same tick stays on the tick edge, where the capture had it. -1 otherwise:
// any input on the tick, as before; in a 1-player level one click moves both
// players, so the tick is theirs together.
int FrameWindowAnalyzer::cbfArmPlayer() const {
    if (!this->splitsByPlayer() || m_index >= m_samples.size()) return -1;
    return Bot::get()->replaySystem().playerFlipped(m_samples[m_index].player2)
               ? 1
               : 0;
}

// GucciBot (2026-11-09): who a sub-tick Retime leg's tail ticks (m_tailArm)
// are armed for. Retime moves only the measured player's inputs in a 2-player
// level (inRetimeTail), so the split on a tail tick is that player's alone,
// with the 2-player fixes on or off: an arm for any input (-1) took the other
// player's click too whenever it shared a tick with a later input of the
// measured one, and split a click the leg never moved. With the fixes on this
// is cbfArmPlayer(). In a 1-player level -1, as before: one click moves both
// players there, and with pairs the tail is both flags' inputs.
int FrameWindowAnalyzer::tailArmPlayer() const {
    if (!m_twoPlayerLevel || m_index >= m_samples.size()) return -1;
    return Bot::get()->replaySystem().playerFlipped(m_samples[m_index].player2)
               ? 1
               : 0;
}

// GucciBot (2026-10-23): the 2-player fixes (anticroom's antics-counter beta.4
// changelog; no source). The joint setup sweep and the entry offset move every
// action from a point on - the other player's clicks too, so a test of one
// player retimed the other, and the other's deaths came out of this one's
// window. In a 2-player level with the 2-player fixes they move only the
// measured player's own inputs; the other player's clicks, and the macro's TPS
// and death actions, which belong to neither, stay where they were recorded.
// The replay plays them all in frame order whatever that does to the macro's
// order (syncDispatch). Otherwise every action moves, as before.
bool FrameWindowAnalyzer::movesWith(size_t k, bool player2) const {
    if (!this->countsByPlayer()) return true;
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    return k < actions.size() && isMeasurableInput(actions[k]) &&
           actions[k].m_player2 == player2;
}

// The entry offset (advanceEntryPass) action k gets: everything from the
// previous input on, or with the 2-player fixes in a 2-player level that
// player's own inputs from there (movesWith). The previous input is the
// measured one's own player's: the entry pass only runs then.
int64_t FrameWindowAnalyzer::entryShift(size_t k) const {
    if (!m_entryActive || k < m_entryPrevAi) return 0;
    if (this->countsByPlayer() &&
        (m_index >= m_samples.size() ||
         !this->movesWith(k, m_samples[m_index].player2)))
        return 0;
    return m_entryOffset;
}

// GucciBot (2026-10-23): the 2-player fixes in a 1-player level (anticroom's
// antics-counter beta.4 changelog keeps a normal dual counted together; no
// source). There one click moves both players, and GucciBot's recorder writes
// it once, under one flag. Some imported macros write a dual's click for each
// player instead: the same press or release under both flags on one tick.
// Counted as two inputs, each test moved one half and left the other playing
// at the recorded time, so the click still landed there and the window
// measured nothing real. With the switch on in a 1-player level such a pair is
// one click: one sample (collectSamples), and every test moves both halves
// (inRetimeTail, followPartner, bufferShiftValid, legReach). A press pair
// counts only if its releases are a pair too, or neither has one, so moving a
// click and its release always moves the whole of both.
void FrameWindowAnalyzer::pairDualClicks() {
    m_partner.clear();
    if (!m_twoPlayer || m_twoPlayerLevel) return;

    size_t pairs = 0;
    auto partner = this->dualPartners(&pairs);
    if (pairs == 0) return;

    m_partner = std::move(partner);
    FWLOG("[fw][samples] 2-player fixes: {} click(s) stored under both players' "
          "flags on one tick, each counted as one click",
          pairs);
}

// GucciBot (2026-11-15): the pairs themselves, for pairDualClicks and for
// Continue's count of what has a window (computeResumePoint), which runs
// outside a run. Empty when there are none.
std::vector<size_t> FrameWindowAnalyzer::dualPartners(size_t* pairsOut) const {
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    std::vector<size_t> partner(actions.size(), NO_INDEX);
    // The same event on the same tick, at the same point in it, under the
    // other flag. A macro is in frame order, so a tick's actions are together.
    for (size_t i = 0; i < actions.size(); i++) {
        if (partner[i] != NO_INDEX || !isMeasurableInput(actions[i])) continue;
        for (size_t j = i + 1;
             j < actions.size() && actions[j].m_frame == actions[i].m_frame; j++) {
            if (partner[j] != NO_INDEX || !isMeasurableInput(actions[j])) continue;
            if (actions[j].m_player2 == actions[i].m_player2 ||
                actions[j].m_type != actions[i].m_type ||
                actions[j].m_holding != actions[i].m_holding ||
                scbf::offsetOf(actions[j]) != scbf::offsetOf(actions[i]))
                continue;
            partner[i] = j;
            partner[j] = i;
            break;
        }
    }

    size_t pairs = 0;
    for (size_t i = 0; i < actions.size(); i++) {
        size_t const j = partner[i];
        if (j == NO_INDEX || j < i) continue;
        if (actions[i].m_holding) {
            size_t const ri = this->pairedReleaseFor(i, false);
            size_t const rj = this->pairedReleaseFor(j, false);
            bool const releasesPair = ri == NO_INDEX
                                          ? rj == NO_INDEX
                                          : rj != NO_INDEX && partner[ri] == rj;
            if (!releasesPair) {
                partner[i] = NO_INDEX;
                partner[j] = NO_INDEX;
                continue;
            }
        }
        pairs++;
    }
    if (pairsOut) *pairsOut = pairs;
    if (pairs == 0) partner.clear();
    return partner;
}

// GucciBot (2026-11-16): the ticks with more than one press of one player.
// Spam and multiclick macros (Nigel's Clubstep 2, Deadlocked 2 and Theory of
// Everything 3 ones; a fast CBF spam can do it too) put press, release,
// press... on one tick. Each press was measured alone: moved, it left the
// tick's other press clicking where it was, and its test ended 11 frames on
// (the next input was on its own tick), so shifts that die in the game came
// out alive and the windows ran out to the Search distance. Real play
// (2026-11-16, KOCMOC with extra presses added on 420, 559 and 1190) died
// where moving the whole tick dies, which is the one-press count. So the tick
// is one click: its first press is measured, its other actions (that
// player's, of that kind, on that tick) go wherever the first press goes, and
// none of them gets a window. For each action, the first press it goes with,
// or NO_INDEX; `lastOut`, when given, gets each first press's last action.
// From the actions' frames as they are (a run's start, or outside a run).
// `partner` is pairDualClicks': the other half of a pair is never a first
// press (it follows its own half). Empty when no tick has two presses.
static std::vector<size_t> tickLeadsOf(std::vector<slc::Action> const& actions,
                                       std::vector<size_t> const& partner,
                                       std::vector<size_t>* lastOut) {
    constexpr size_t NONE = static_cast<size_t>(-1);
    std::vector<size_t> lead;
    std::vector<size_t> last;
    auto const half = [&](size_t k) {
        return k < partner.size() && partner[k] != NONE && partner[k] < k;
    };
    for (size_t i = 0; i < actions.size(); i++) {
        if (!isMeasurableInput(actions[i]) || !actions[i].m_holding || half(i)) continue;
        if (i < lead.size() && lead[i] != NONE) continue;
        size_t end = i;
        bool another = false;
        for (size_t j = i + 1; j < actions.size() && actions[j].m_frame == actions[i].m_frame; j++) {
            if (!isMeasurableInput(actions[j]) || actions[j].m_player2 != actions[i].m_player2 ||
                actions[j].m_type != actions[i].m_type)
                continue;
            end = j;
            if (actions[j].m_holding) another = true;
        }
        if (!another) continue;
        if (lead.empty()) {
            lead.assign(actions.size(), NONE);
            last.assign(actions.size(), NONE);
        }
        last[i] = end;
        for (size_t j = i + 1; j <= end; j++)
            if (isMeasurableInput(actions[j]) && actions[j].m_player2 == actions[i].m_player2 &&
                actions[j].m_type == actions[i].m_type)
                lead[j] = i;
    }
    if (lastOut) *lastOut = std::move(last);
    return lead;
}

void FrameWindowAnalyzer::groupTickPresses() {
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    m_tickLead = tickLeadsOf(actions, m_partner, &m_tickLast);
    if (m_tickLead.empty()) return;
    size_t ticks = 0;
    size_t presses = 0;
    for (size_t k = 0; k < actions.size(); k++) {
        if (m_tickLast[k] != NO_INDEX) ticks++;
        if (m_tickLead[k] != NO_INDEX && actions[k].m_holding) presses++;
    }
    FWLOG("[fw][samples] same-tick presses: {} tick(s) with more than one press of a player, {} more press(es) "
          "on them, each tick counted as one click",
          ticks, presses);
}

// GucciBot (2026-10-23): the other half of a pair (pairDualClicks) goes where
// action k was just placed: the same tick, the same point in it.
// GucciBot (2026-11-16): and the rest of a same-tick click (groupTickPresses)
// goes with its first press: each by as much as the first press moved, from
// its own recorded spot, as a sub-tick Retime leg moves its tail.
void FrameWindowAnalyzer::followPartner(size_t k) {
    auto& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    if (size_t const partner = this->partnerOf(k); partner != NO_INDEX) {
        actions[partner].m_frame = actions[k].m_frame;
        scbf::setOffset(actions[partner], scbf::offsetOf(actions[k]));
    }
    size_t const last = this->tickLastOf(k);
    if (last == k || last >= actions.size() || last >= m_originalFrames.size() ||
        last >= m_originalOffsets.size())
        return;
    // GucciBot (2026-12-21): the whole frames the first press moved, and the
    // part of one, apart. As one number the move could come out a hair short
    // of whole (132.3 - 131.3), which put a press on the tick's edge a frame
    // early: before its own first press, where playback never gets past it.
    int64_t const frames = static_cast<int64_t>(actions[k].m_frame) -
                           static_cast<int64_t>(m_originalFrames[k]);
    double const part = scbf::offsetOf(actions[k]) - m_originalOffsets[k];
    for (size_t j = k + 1; j <= last; j++) {
        if (!this->inTickOf(j, k)) continue;
        double at = m_originalOffsets[j] + part;
        if (double const edge = std::round(at); std::abs(at - edge) < 1e-9)
            at = edge;
        double const whole = std::floor(at);
        int64_t const frame = static_cast<int64_t>(m_originalFrames[j]) +
                              frames + static_cast<int64_t>(whole);
        actions[j].m_frame = static_cast<uint64_t>(std::max<int64_t>(frame, 0));
        scbf::setOffset(actions[j], frame >= 0 ? at - whole : 0.0);
        if (size_t const partner = this->partnerOf(j); partner != NO_INDEX) {
            actions[partner].m_frame = actions[j].m_frame;
            scbf::setOffset(actions[partner], scbf::offsetOf(actions[j]));
        }
    }
}

// GucciBot (2026-10-23): whether a Retime move of input `ai` (a `player2` one)
// carries action k: the input and the rest of its player's inputs, as before.
// In a 1-player level whose macro has pairs (pairDualClicks), every input from
// it on under either flag: one click moves both players there, so the two
// flags are one stream of clicks, and a pair moves as one.
bool FrameWindowAnalyzer::inRetimeTail(size_t k, size_t ai, bool player2) const {
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    return k >= ai && isMeasurableInput(actions[k]) &&
           (actions[k].m_player2 == player2 || !m_partner.empty());
}

// GucciBot (2026-11-10): through GucciEngine's mute holds, shared with the
// Pathfinder (and, until it was removed later that day, Calculate's "Mute
// while it runs" switch). Each used to save the volumes it found, so the
// switch saved this mute's zeros and put them back after this one had
// restored the player's volumes.
void FrameWindowAnalyzer::muteAudio() {
    if (m_mutedAudio) return;
    // Set only when the hold counted, so unmuteAudio releases only its own.
    m_mutedAudio = gucci::GucciEngine::get()->holdMute();
}

void FrameWindowAnalyzer::unmuteAudio() {
    if (!m_mutedAudio) return;
    gucci::GucciEngine::get()->releaseMute();
    m_mutedAudio = false;
}

FrameWindowAnalyzer::Report FrameWindowAnalyzer::start(PlayLayer* pl) {
    return this->startRange(pl, 0, UINT32_MAX);
}

FrameWindowAnalyzer::Report FrameWindowAnalyzer::startRange(PlayLayer* pl,
                                                            uint32_t from,
                                                            uint32_t to) {
    return this->startRun(pl, from, to, false);
}

// GucciBot (2026-11-15): Continue from where it stopped. A user ran Calculate
// on a level for 7 hours, saved the macro with its windows when the run had
// stopped at about 85%, and had no way on but a whole run again.
//
// The keys are frame, player flag and release, as everywhere a window is
// matched to its input (resultFor, mergeKept, allInputs), and the flag must
// match in every level. A click stored under both flags that the 2-player
// fixes count as one (pairDualClicks) has one window, its first half's, and
// its other half is no click of its own here, as in collectSamples. (Until
// the review the same day, a 1-player level took a window under either flag:
// then a press on the same tick under the other flag that wasn't paired, so
// had a window of its own to get, was taken as counted and never measured.)
namespace {
// One input's key packed in one number, so a sorted list of them is searched
// with binary_search: the frame, then release, then the player-2 flag.
uint64_t resumeKey(uint32_t frame, bool player2, bool release) {
    return (static_cast<uint64_t>(frame) << 2) | (release ? 2u : 0u) |
           (player2 ? 1u : 0u);
}
// Only the windows before `before` (recountFrom): those from it on are an
// older run's that the run that stopped was counting again.
std::vector<uint64_t> resumeKeysOf(std::vector<FrameWindowMark> const& marks,
                                   uint32_t before) {
    std::vector<uint64_t> keys;
    keys.reserve(marks.size());
    for (auto const& mk : marks)
        if (mk.frame < before)
            keys.push_back(resumeKey(mk.frame, mk.player2, mk.release));
    std::sort(keys.begin(), keys.end());
    return keys;
}
bool resumeKeyHeld(std::vector<uint64_t> const& keys, uint32_t frame,
                   bool player2, bool release) {
    return std::binary_search(keys.begin(), keys.end(),
                              resumeKey(frame, player2, release));
}
bool twoPlayerLevelOf(PlayLayer* pl) {
    return pl && pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode;
}
// GucciBot (2026-12-22): how many Time Warp triggers (object 1935) the level
// has: what changes the time warp in the middle of a level (startRun).
int timeWarpTriggersIn(PlayLayer* pl) {
    int found = 0;
    if (pl && pl->m_objects)
        for (auto* obj : CCArrayExt<GameObject*>(pl->m_objects))
            if (obj && obj->m_objectID == 1935) found++;
    return found;
}
}  // namespace

FrameWindowAnalyzer::ResumePoint FrameWindowAnalyzer::resumePoint(
    PlayLayer* pl) const {
    // A cheap key over what the answer depends on: the windows (their count
    // and generation) and every input's frame, kind and flag.
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    uint64_t key = 1469598103934665603ull;
    auto const mix = [&key](uint64_t v) {
        key ^= v;
        key *= 1099511628211ull;
    };
    mix(m_generation);
    mix(m_results.size());
    mix(m_recountFrom);
    mix(actions.size());
    mix(twoPlayerLevelOf(pl) ? 1 : 2);
    mix(m_twoPlayerFixes->inner() ? 3 : 4);
    for (auto const& a : actions)
        mix((static_cast<uint64_t>(a.m_frame) << 8) |
            (static_cast<uint64_t>(a.m_type) << 2) | (a.m_holding ? 2u : 0u) |
            (a.m_player2 ? 1u : 0u));
    if (!m_haveResumeCache || key != m_resumeCacheKey) {
        m_resumeCache = this->computeResumePoint(pl);
        m_resumeCacheKey = key;
        m_haveResumeCache = true;
    }
    return m_resumeCache;
}

FrameWindowAnalyzer::ResumePoint FrameWindowAnalyzer::computeResumePoint(
    PlayLayer* pl) const {
    ResumePoint rp;
    if (m_results.empty()) return rp;
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    auto const keys = resumeKeysOf(m_results, m_recountFrom);
    // Every window, for saying when old ones get counted again.
    auto const allKeys = m_recountFrom == UINT32_MAX
                             ? std::vector<uint64_t>{}
                             : resumeKeysOf(m_results, UINT32_MAX);
    // The pairs the next run makes (pairDualClicks): each is one click.
    std::vector<size_t> const partner =
        m_twoPlayerFixes->inner() && !twoPlayerLevelOf(pl)
            ? this->dualPartners(nullptr)
            : std::vector<size_t>{};
    // GucciBot (2026-11-16): and a same-tick click (groupTickPresses) is one
    // input: its first press's window is the click's.
    auto const leads = tickLeadsOf(actions, partner, nullptr);
    int presses = 0;
    bool found = false;
    for (size_t i = 0; i < actions.size(); i++) {
        auto const& a = actions[i];
        if (!isMeasurableInput(a) || !a.m_holding) continue;
        if (i < partner.size() && partner[i] != NO_INDEX && partner[i] < i)
            continue;
        if (i < leads.size() && leads[i] != NO_INDEX) continue;
        presses++;
        uint32_t const frame = static_cast<uint32_t>(a.m_frame);
        if (resumeKeyHeld(keys, frame, a.m_player2, false)) {
            rp.counted++;
            continue;
        }
        if (frame >= m_recountFrom &&
            resumeKeyHeld(allKeys, frame, a.m_player2, false))
            rp.recount = true;
        rp.left++;
        // The earliest, in case the actions aren't in frame order.
        if (!found || frame < rp.frame) {
            found = true;
            rp.frame = frame;
            rp.number = presses;
        }
    }
    // A run that stopped before it counted any click, with the older
    // windows it was counting again kept (recount), shows it too: its
    // report says Continue counts those again.
    rp.valid = rp.left > 0 && (rp.counted > 0 || rp.recount);
    return rp;
}

FrameWindowAnalyzer::Report FrameWindowAnalyzer::startResume(PlayLayer* pl) {
    Report report;
    if (m_running) {
        report.message = "Already running.";
        return report;
    }
    auto const rp = this->computeResumePoint(pl);
    if (!rp.valid) {
        report.message = rp.counted == 0
                             ? "Nothing is counted yet. Press Calculate."
                             : "Every click already has a window.";
        return report;
    }
    // From just after the last window before that click: a release between
    // them is where a run can stop too (a wave or ship release), and the
    // release filter leaves out again any of them it left out before.
    // Only the windows this one keeps count for that (those before where the
    // run before it stopped, recountFrom): an older one carried past there is
    // counted again, so a run that stopped on a release with an older window
    // counts that release again rather than starting past it and dropping it.
    uint32_t const keptBefore = std::min(rp.frame, m_recountFrom);
    uint32_t from = 0;
    for (auto const& mk : m_results)
        if (mk.frame < keptBefore) from = std::max(from, mk.frame + 1);
    m_resumeNumber = rp.number;
    return this->startRun(pl, from, UINT32_MAX, true);
}

bool FrameWindowAnalyzer::resumeCounted(uint32_t frame, bool player2,
                                        bool release) const {
    return resumeKeyHeld(m_resumeKeys, frame, player2, release);
}

FrameWindowAnalyzer::Report FrameWindowAnalyzer::startRun(PlayLayer* pl,
                                                          uint32_t from,
                                                          uint32_t to,
                                                          bool resume) {
    Report report;

    auto bot = Bot::get();
    auto& updater = bot->updater();
    auto& rs = bot->replaySystem();
    auto& pf = bot->practiceFix();

    if (m_running) {
        report.message = "Already running.";
        return report;
    }
    if (m_trip.active) {
        report.message = fmt::format("Still going back to frame {}.",
                                     m_trip.frame);
        return report;
    }
    // (before anything here looks at the player's mode and settings)
    gucci::visual::Meter::get().makeWay();
    if (!pl) {
        report.message = "Enter a level first.";
        return report;
    }
    if (rs.m_actionAtom.m_actions.empty()) {
        report.message = "No macro loaded. Load one to analyze.";
        return report;
    }
    if (!bot->isPlaying()) {
        report.message = "It needs Play mode: set Mode to Play first.";
        return report;
    }
    if (updater.m_preventDeath) {
        report.message =
            "Turn off Prevent Death first: with it on, every shifted frame"
            "survives and every window reads as the maximum.";
        return report;
    }
    if (double const runTps = updater.m_tps, macroTps = rs.m_initialTPS;
        macroTps > 0.0 && std::abs(runTps - macroTps) > 0.5) {
        report.message = fmt::format(
            "TPS is {:.0f} but this macro was recorded at {:.0f}. Windows are "
            "counted in frames at the running rate, so they would come out "
            "{:.2g}x off and the macro may not even replay. Set TPS to {:.0f}.",
            runTps, macroTps, macroTps / std::max(1.0, runTps), macroTps);
        log::error("[fw][start] REFUSED: {}", report.message);
        return report;
    }

    // GucciBot (2026-11-15): a Continue is a partial run even from frame 0.
    bool const partial = resume || from > 0 || to != UINT32_MAX;
    if (partial && !m_results.empty() &&
        std::abs(m_resultsTps - updater.m_tps) > 0.5) {
        report.message = fmt::format(
            "These windows were counted at {:.0f} TPS. Switch back or clear "
            "them first.",
            m_resultsTps);
        return report;
    }

    std::vector<FrameWindowMark> kept;
    std::vector<FrameWindowMessage> keptMessages;
    // GucciBot: hand-typed windows outlive the run (finish() puts them back).
    m_manualKept.clear();
    for (auto const& mk : m_results)
        if (mk.manual) m_manualKept.push_back(mk);
    if (partial)
        kept = m_results;
    // GucciBot (2026-11-15): the older windows this run counts again, aside,
    // so a run that stops keeps those of the inputs it hadn't reached
    // (finish, runSnapshot): every one for a whole run (it clears them), and
    // for a Continue those from where the run before it stopped (recountFrom)
    // on, which it counts again (taken out of the ones it keeps, so one it
    // can't count goes as in a whole run). Typed ones are m_manualKept's.
    uint32_t const recountFrom = m_recountFrom;
    bool const olderP2Count = m_olderP2Count;
    bool const gdIgnoreDamage = m_gdIgnoreDamage;
    std::vector<FrameWindowMark> recountOld;
    bool const recounting = !partial || (resume && recountFrom != UINT32_MAX);
    if (recounting) {
        uint32_t const at = partial ? recountFrom : 0;
        for (auto const& mk : m_results)
            if (!mk.manual && mk.frame >= at) recountOld.push_back(mk);
        if (partial)
            std::erase_if(kept, [at](FrameWindowMark const& mk) {
                return !mk.manual && mk.frame >= at;
            });
    }
    // GucciBot (2026-10-29): so do the text messages, a whole run's too (it
    // cleared them, typed ones were lost), each on the inputs it stood on.
    keptMessages = m_messages;
    auto anchors = this->anchorMessages();
    // GucciBot (2026-11-15): what a Continue leaves alone, taken before the
    // results are cleared for the run (mergeKept puts them back after it).
    m_resume = resume;
    m_resumeKeys = resume ? resumeKeysOf(m_results, recountFrom) : std::vector<uint64_t>{};
    m_resumePrevDesynced = resume ? m_desynced : 0;
    m_skippedKeys.clear();
    m_probeMask.clear();
    m_probeStartIndex = 0;
    m_stoppedByPlayer = false;
    m_stoppedShort = false;
    m_stopAt = UINT32_MAX;
    m_recountOld.clear();
    if (!resume) m_resumeNumber = 0;
    // (A refused run gets its windows back whole: those in recountOld, and
    // for a whole run its typed ones, are put back too. Until 2026-11-15 a
    // whole run refused here had cleared them.)
    auto const restore = [&] {
        m_results = std::move(kept);
        m_results.insert(m_results.end(), recountOld.begin(), recountOld.end());
        if (!partial)
            m_results.insert(m_results.end(), m_manualKept.begin(), m_manualKept.end());
        std::stable_sort(m_results.begin(), m_results.end(),
                         [](auto const& a, auto const& b) { return a.frame < b.frame; });
        m_messages = std::move(keptMessages);
        m_recountFrom = recountFrom;
        m_olderP2Count = olderP2Count;
        m_gdIgnoreDamage = gdIgnoreDamage;
        m_generation++;
        // GucciBot (2026-11-16): and the click maps collectSamples built, which
        // only finish() cleared, so a run refused after them ("No input in that
        // range.") left them for the next macro (review of 0615bdd).
        m_partner.clear();
        m_tickLead.clear();
        m_tickLast.clear();
    };

    this->clear();
    m_recountFrom = recountFrom;  // (clear() drops it; the run's end sets it)
    m_olderP2Count = olderP2Count;
    // GucciBot (2026-11-17): every run keeps the earlier mark, since a run
    // that stops short keeps the older windows it hadn't reached (a whole
    // run's too: finish, runSnapshot). Only a whole run that counts every
    // input again replaces it, with what it saw itself (finish).
    m_gdIgnoreDamage = gdIgnoreDamage;
    m_gdIgnoreDamageSeen = false;
    m_runLevelName.clear();
    if (auto* pl = PlayLayer::get(); pl && pl->m_level)
        m_runLevelName = pl->m_level->m_levelName;

    m_sweep = std::clamp(m_sweepRange->inner(), 1, MAX_SWEEP);
    m_maxWin = std::max(0, m_maxWindow->inner());
    m_horizon = std::max(MIN_HORIZON, m_maxFrames->inner());
    m_slack_ = std::max(0, m_slack->inner());
    m_recovery = std::max(0, m_recoveryRange->inner());
    m_algo = static_cast<Algorithm>(m_algorithm->inner());
    m_pastNext = m_checkPastNext->inner();
    // GucciBot (2026-10-23): taken once, so a run is all one search or the other.
    m_fastSub = m_fastSubtick->inner();
    // GucciBot (2026-10-23): the 2-player fixes hold for the whole run, so
    // flipping the switch mid-run changes nothing until the next one.
    m_twoPlayer = m_twoPlayerFixes->inner();
    m_twoPlayerLevel = pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode;
    m_fixedEvents = std::any_of(rs.m_actionAtom.m_actions.begin(), rs.m_actionAtom.m_actions.end(),
                                [](slc::Action const& a) {
                                    return a.m_type == slc::ActionType::TPS || a.m_type == slc::ActionType::Player;
                                });
    // GucciBot (2026-12-22): a level with Time Warp triggers is counted one
    // tick an update, as the capture pass runs it and as a macro plays back.
    // In a batch the ticks after the trigger went wrong on both games. GD
    // 2.2081 takes the new time warp once the update's ticks are done, so the
    // rest of the batch kept the old speed. GD 2.2091 takes it at the tick's
    // end and runs the ticks that are left in a second update, which got the
    // whole batch again. The leg then met the next obstacles somewhere else
    // than the level would have it, and the window came out short, or long.
    int const timeWarps = timeWarpTriggersIn(pl);
    m_timeWarpLevel = timeWarps > 0;
    // GucciBot (2026-11-16): the experimental sub-tick rules, for this run.
    m_offTickEdges = m_subtickOffTickEdgesV->inner();
    m_steerMerge = m_steerSubtickMergeV->inner();
    m_dispatchLegArmed = false;
    // GucciBot (2026-11-10): Ship Steering, taken once per run (floor 50 ms).
    m_steerOn = m_shipSteering->inner();
    m_steerReactMs = std::clamp(m_steerReaction->inner(), 50, 500);
    // GucciBot (2026-12-27): and whether the total difficulty can use it.
    m_forTotal = gucci::fwstore::enoughForTotal(updater.m_tps);

    if (!this->collectSamples()) {
        // (A whole run's results were cleared already; its messages come back.)
        restore();
        report.message = "The macro has no clicks to measure.";
        return report;
    }
    // GucciBot (2026-11-01): the start message counts the inputs the way the
    // report adds them up (measured, not measured, filtered out), so before
    // any release is left out. Counted after the fold below, it said
    // "Analyzing 1301 inputs." on Clubstep 2 to a report of 1027: 613
    // releases on their own click's tick were folded into those clicks
    // already, and 274 that can't matter in their game mode went after the
    // capture pass, which is what sees the mode (applyOrbAwareSkip).
    auto const asked = [&](Sample const& s) {
        if (resume && this->resumeCounted(s.frame, s.player2, s.release))
            return false;
        return !partial || (s.frame >= from && s.frame <= to);
    };
    size_t const askedCount =
        std::count_if(m_samples.begin(), m_samples.end(), asked);
    bool const askedRelease =
        std::any_of(m_samples.begin(), m_samples.end(),
                    [&](Sample const& s) { return s.release && asked(s); });
    this->foldSwiftClicks();

    size_t inRange = m_samples.size();
    if (partial) {
        // GucciBot (2026-11-15): saturated. `to` is UINT32_MAX for a range
        // with no end (Continue, the MCP tool's default), and to + horizon
        // wrapped to a few frames, so every input past the first few was cut.
        uint32_t const horizon = static_cast<uint32_t>(m_horizon);
        uint32_t const tail =
            to > UINT32_MAX - horizon ? UINT32_MAX : to + horizon;
        std::erase_if(m_samples,
                      [tail](Sample const& s) { return s.frame > tail; });
        inRange = std::count_if(m_samples.begin(), m_samples.end(), asked);
        if (inRange == 0) {
            restore();
            report.message = resume ? "Every input already has a window."
                                    : "No input in that range.";
            return report;
        }
    }

    m_partial = partial;
    m_probeFrom = from;
    m_probeTo = to;
    m_keptResults = std::move(kept);
    m_recountOld = std::move(recountOld);
    m_recounting = recounting;
    m_keptMessages = std::move(keptMessages);
    m_keptMessageAnchors = std::move(anchors);

    FWLOG(
        "[fw][start] level=\"{}\" id={} replay=\"{}\" tps={:.0f} macroTps={:.0f} "
        "actions={} samples={} "
        "sweep={} maxWindow={} horizon={} slack={} recovery={} algo={} "
        "fullRange={} pastNext={} fastSubtick={} budget={}ms twoPlayerFixes={} twoPlayerLevel={}",
        pl->m_level ? std::string(pl->m_level->m_levelName) : std::string{"?"},
        pl->m_level ? pl->m_level->m_levelID.value() : 0, rs.m_replayName,
        updater.m_tps, rs.m_initialTPS,
        rs.m_actionAtom.m_actions.size(), m_samples.size(), m_sweep, m_maxWin,
        m_horizon, m_slack_, m_recovery, static_cast<int>(m_algo),
        m_fullRangeSweep->inner(), m_pastNext, m_fastSub, m_budgetMs->inner(), m_twoPlayer,
        m_twoPlayerLevel);

    FWLOG("[fw][start] turbo={} turboBudget={}ms adaptive={} share={}% max={}ms",
          m_turbo->inner(), m_turboBudgetMs->inner(),
          m_adaptiveBudget->inner(), m_budgetSharePercent->inner(),
          m_maxBudgetMs->inner());
    if (m_timeWarpLevel)
        FWLOG("[fw][start] {} Time Warp trigger(s) in the level: one tick an "
              "update for this run (the Tick batch setting is {})",
              timeWarps, m_stepBatch->inner());

    m_restoreNanos = 0;
    m_restoreCount = 0;
    m_tickNanos = 0;
    m_warnedResolution = false;

    m_running = true;
    m_runStart = Clock::now();
    m_restoreFailed = false;
    m_haveLastTickCall = false;
    m_capturePath.clear();
    m_line[0].clear();
    m_line[1].clear();
    m_captureNoclip = false;
    m_camHasTarget = false;
    m_captureDeathFrame = UINT32_MAX;
    m_captureDeaths.clear();
    m_trailChecked = false;
    m_trailDiverged = false;
    m_trailCursor = 0;
    m_triedHardReset = false;
    m_resyncFailures = 0;
    m_resyncGaveUp = false;
    m_pathDiverged = false;
    // GucciBot (2026-11-18): a run that stopped mid-leg (time cap, cancel,
    // quit) left the trace's last frame behind, and the next run's first
    // leg read the step back to frame 0 as a jump ("frame jumped 672 -> 0").
    g_traceLastFrame = UINT32_MAX;
    m_baseTps = Bot::get()->updater().m_tps;
    m_resultsTps = m_baseTps;
    // GucciBot (2026-11-10): Ship Steering's run state. Its own start line,
    // so the start line scripts read stays as it was.
    this->clearSteer();
    m_steerTot = {};
    FWLOG("[fw][start] steering={} reaction={}ms ({} ticks at {:.0f} TPS) margin={:.2f} dwell={} look={} "
          "handback dy={:.1f} dvy={:.1f}",
          m_steerOn ? "on" : "off", m_steerReactMs, gucci::steer::reactTicks(m_steerReactMs, m_baseTps),
          m_baseTps, gucci::steer::kSwitchMargin, gucci::steer::ticksAt(gucci::steer::kDwell240, m_baseTps),
          gucci::steer::ticksAt(gucci::steer::kLook240, m_baseTps), gucci::steer::kHandbackDy,
          gucci::steer::kHandbackDvy);
    m_probeDied = false;
    m_captureHeartbeat = 0;
    m_legCounter = 0;
    m_fineLegsRun = 0;
    m_index = 0;
    m_total = m_samples.size();
    m_stageId = Stage::Capture;
    m_status = "Capturing";
    m_stage = "capture";

    m_trailP1 = bot->trailBuffer().stream(0);
    m_trailP2 = bot->trailBuffer().stream(1);
    // Every test leg dies on a trail spike: those deaths go to
    // guccibot_fw.log, counted, until finish().
    bot->trailBuffer().beginQuietKills();
    g_fwFileOnlyLines = 0;

    m_wasPaused = updater.isPaused();
    updater.setPaused(true);
    updater.m_predicting = true;
    this->muteAudio();

    m_savedCanDie = updater.m_canDie;
    m_savedExpectsDeath = updater.m_expectsDeath;
    updater.m_canDie = false;
    updater.m_expectsDeath = false;

    if (!pf.m_savedCheckpoints.empty()) pl->removeAllCheckpoints();
    pf.clearStoredFrames();
    pf.removeAll();
    logPlayerState("pre-reset", pl->m_player1);
    pl->resetLevel();
    rs.onReset(0);
    // GucciBot (2026-10-23): with the 2-player fixes in a 2-player level, the
    // replay walks the actions in frame order from here to the end of the run.
    this->syncDispatch();
    // Right here is the state the capture pass starts from. On Congregation
    // the capture runs the level at the wrong speed and diverges from frame
    // 1, and nothing logged the speed at this exact moment -- the statediff
    // dumps only fire later, inside legs, by which point a checkpoint restore
    // has already put the right value back and hidden it.
    logPlayerState("capture-start", pl->m_player1);

    report.ok = true;
    report.message = fmt::format("Analyzing {} inputs.", askedCount);
    // GucciBot (2026-11-15): a Continue says where it picks up and what stays.
    if (resume)
        report.message = fmt::format(
            "Continuing from click {}: {} input(s) to count, {} window(s) "
            "kept.",
            m_resumeNumber, askedCount, m_keptResults.size());
    if (askedRelease)
        report.message +=
            " Releases that can't matter are left out, so fewer may be "
            "measured.";
    return report;
}

bool FrameWindowAnalyzer::cameraLocked() const {
    return m_running && m_analysisVisuals->inner() && m_lockCamera->inner();
}

bool FrameWindowAnalyzer::hideSpawnEffects() const {
    return m_running && m_analysisVisuals->inner() &&
           m_hideSpawnEffects->inner();
}

void FrameWindowAnalyzer::setCameraTarget(cocos2d::CCPoint p) {
    if (!m_camHasTarget) {
        m_camFrom = p;
        m_camTo = p;
        m_camHasTarget = true;
        m_camStart = std::chrono::steady_clock::now();
        return;
    }

    if (std::abs(p.x - m_camTo.x) < 0.5f && std::abs(p.y - m_camTo.y) < 0.5f)
        return;

    m_camFrom = this->cameraPoint();
    m_camTo = p;
    m_camStart = std::chrono::steady_clock::now();
}

cocos2d::CCPoint FrameWindowAnalyzer::cameraPoint() {
    if (!m_camHasTarget) return m_camTo;

    constexpr double kSlide = 0.3;
    double const elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                      m_camStart)
            .count();

    if (elapsed >= kSlide) return m_camTo;

    float t = static_cast<float>(elapsed / kSlide);
    t = 1.f - (1.f - t) * (1.f - t) * (1.f - t);

    return {m_camFrom.x + (m_camTo.x - m_camFrom.x) * t,
            m_camFrom.y + (m_camTo.y - m_camFrom.y) * t};
}

bool FrameWindowAnalyzer::setupChainable(Sample const& s) {
    if (s.release) return false;
    return s.gamemode != 'V';
}

void FrameWindowAnalyzer::detectSetupGroups() {
    m_setupGroups.clear();
    m_setupGroupCursor = 0;
    m_inSetupGroup.assign(m_samples.size(), false);
    m_setupRange.assign(m_samples.size(), {0, 0});
    m_sampleBand.assign(m_samples.size(), {0, 0});
    if (!m_jointSetupSweep->inner()) return;

    // GucciBot (2026-12-20): a group's presses are adjacent actions, as in
    // anticroom's original, which outside platformer never holds: a press
    // always has its release between it and the next press, so no group ever
    // formed there (DenisGMD, 12-15: "never shows a range"). With Across
    // releases on, a group may also skip the previous press's releases: the
    // same player's, not measured themselves (a measured one is a sample of
    // its own and ends the group above). They move with their own press
    // (applySetupFrames), and room below is still measured from the action
    // right before this press, so a moved press never crosses them. Off, the
    // groups are the adjacent ones, as before.
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    bool const acrossReleases = m_setupAcrossReleases->inner();
    auto const onlyReleasesBetween = [&](size_t prevAi, size_t ai, bool p2) {
        if (ai <= prevAi || ai >= actions.size()) return false;
        if (!acrossReleases) return ai == prevAi + 1;
        for (size_t k = prevAi + 1; k < ai; k++) {
            auto const& a = actions[k];
            if (!a.isInput() || a.m_holding || a.m_player2 != p2) return false;
        }
        return true;
    };

    size_t start = 0;
    while (start < m_samples.size()) {
        if (!setupChainable(m_samples[start])) {
            start++;
            continue;
        }

        size_t end = start + 1;
        bool trimmed = false;
        long combos = 2L * static_cast<long>(m_sweep) + 1;

        while (end < m_samples.size()) {
            if (!setupChainable(m_samples[end])) break;
            if (m_samples[end].player2 != m_samples[start].player2) break;

            size_t const cai = m_samples[end].actionIndex;
            if (!onlyReleasesBetween(m_samples[end - 1].actionIndex, cai,
                                     m_samples[start].player2))
                break;

            long const room = static_cast<long>(m_samples[end].frame) -
                              static_cast<long>(m_originalFrames[cai - 1]) - 1;
            if (room >= static_cast<long>(m_sweep)) break;

            // GucciBot (2026-12-20): the input's two limits (beginSetupGroup),
            // earlier from the action right before it, later from the
            // previous input: one range of 2 * room + 1 when they're adjacent.
            long const earlier = std::clamp<long>(room, 0, m_sweep);
            long const later = std::clamp<long>(
                static_cast<long>(m_samples[end].frame) -
                    static_cast<long>(
                        m_originalFrames[m_samples[end - 1].actionIndex]) -
                    1,
                0, m_sweep);
            long const grown = combos * (earlier + later + 1);
            if (grown > MAX_SETUP_COMBOS) {
                trimmed = true;
                break;
            }
            combos = grown;
            end++;
        }

        size_t const count = end - start;
        if (count >= 2) {
            m_setupGroups.push_back({start, count});
            for (size_t i = start; i < end; i++) m_inSetupGroup[i] = true;
            FWLOG(
                "[fw][setup] group: samples {}..{} (frames {}..{}), up to {} "
                "joint legs{}",
                start + 1, end, m_samples[start].frame,
                m_samples[end - 1].frame, combos,
                trimmed ? " (capped at the leg budget)" : "");
        }
        start = end;
    }
}

void FrameWindowAnalyzer::applySetupFrames(SetupGroup const& sg,
                                           int leaderShift,
                                           std::vector<int> const& combo) {
    auto& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    size_t const aiF = m_samples[sg.first].actionIndex;

    std::vector<size_t> groupAi(sg.count);
    for (size_t j = 0; j < sg.count; j++)
        groupAi[j] = m_samples[sg.first + j].actionIndex;
    // GucciBot (2026-10-23): a group is one player's (detectSetupGroups).
    bool const groupP2 = m_samples[sg.first].player2;

    for (size_t k = 0; k < actions.size(); k++) {
        int64_t shift = 0;
        // GucciBot (2026-10-23): with the 2-player fixes in a 2-player level,
        // only the group's player's inputs (movesWith).
        if (k >= aiF && this->movesWith(k, groupP2)) {
            shift = leaderShift;
            for (size_t j = 1; j < sg.count; j++)
                if (k >= groupAi[j]) shift += combo[j - 1];
        }
        actions[k].m_frame = static_cast<uint64_t>(std::max<int64_t>(
            static_cast<int64_t>(m_originalFrames[k]) + shift, 0));
    }
    // GucciBot (2026-10-23): a pair's other half goes with its input
    // (pairDualClicks); nothing without pairs.
    for (size_t const ai : groupAi) this->followPartner(ai);
}

void FrameWindowAnalyzer::beginSetupGroup(SetupGroup const& sg) {
    // GucciBot (2026-12-20): two limits where anticroom's original has one
    // range either way, the spacing to the group's previous input. Earlier:
    // from the action right before this input, which with Across releases is
    // the previous press's release (detectSetupGroups), as detectSetupGroups'
    // room is, so a moved press stays after it. Later: that spacing, as
    // before. A later move takes this input and everything after it along
    // (applySetupFrames), so it never passes anything, and measured from the
    // release it would have capped "Can be from x to y" below the input's
    // own window (the 12-20 review, wf_72fdb345-95b). With adjacent inputs
    // the two are the same action, and both limits the old range.
    m_setupFollowerEarlier.assign(sg.count - 1, 0);
    m_setupFollowerLater.assign(sg.count - 1, 0);
    long const sweep = static_cast<long>(m_sweep);
    for (size_t j = 1; j < sg.count; j++) {
        size_t const aiCur = m_samples[sg.first + j].actionIndex;
        size_t const aiPrev = m_samples[sg.first + j - 1].actionIndex;
        long const cur = static_cast<long>(m_originalFrames[aiCur]);
        m_setupFollowerEarlier[j - 1] = static_cast<int>(std::clamp<long>(
            cur - static_cast<long>(m_originalFrames[aiCur - 1]) - 1, 0, sweep));
        m_setupFollowerLater[j - 1] = static_cast<int>(std::clamp<long>(
            cur - static_cast<long>(m_originalFrames[aiPrev]) - 1, 0, sweep));
    }

    m_setupLeaderShift = -m_maxNeg;
    m_setupCombo.assign(sg.count - 1, 0);
    for (size_t j = 0; j < m_setupCombo.size(); j++)
        m_setupCombo[j] = -m_setupFollowerEarlier[j];

    m_setupSurvivors.clear();
    if (m_setupRange.size() != m_samples.size())
        m_setupRange.assign(m_samples.size(), {0, 0});

    m_setupLegActive = false;

    long combos = m_maxNeg + m_maxPos + 1;
    for (size_t j = 0; j < m_setupFollowerEarlier.size(); j++)
        combos *= m_setupFollowerEarlier[j] + m_setupFollowerLater[j] + 1;
    FWLOG(
        "[fw][setup] resolving group at samples {}..{}: leader range "
        "-{}..+{}, {} follower(s), up to {} joint legs",
        sg.first + 1, sg.first + sg.count, m_maxNeg, m_maxPos,
        sg.count - 1, combos);
}

void FrameWindowAnalyzer::beginSetupLeg(SetupGroup const& sg) {
    cbf::Engine::get()->reset();

    if (!this->restoreToBranch()) return;
    this->openTrailLeg();  // GucciBot (2026-10-23): a leg starts, for the Leg Trail

    this->applySetupFrames(sg, m_setupLeaderShift, m_setupCombo);
    this->syncDispatch(true);  // GucciBot (2026-10-23): the 2-player fixes

    size_t const lastAi = m_samples[sg.first + sg.count - 1].actionIndex;
    int totalShift = m_setupLeaderShift;
    for (int o : m_setupCombo) totalShift += o;
    int64_t const lastFrame =
        static_cast<int64_t>(m_originalFrames[lastAi]) + totalShift;

    int64_t const reach = this->legReach(
        lastAi, lastFrame, this->pairedReleaseFor(lastAi), m_pastNext);

    m_setupLegTarget =
        static_cast<uint32_t>(std::max<int64_t>(lastFrame + reach, 0));
    m_setupLegActive = true;
    m_legCounter++;
}

bool FrameWindowAnalyzer::advanceSetupCombo(SetupGroup const& sg) {
    for (size_t j = 0; j < m_setupCombo.size(); j++) {
        m_setupCombo[j]++;
        if (m_setupCombo[j] <= m_setupFollowerLater[j]) return true;
        m_setupCombo[j] = -m_setupFollowerEarlier[j];
    }

    m_setupLeaderShift++;
    if (m_setupLeaderShift <= m_maxPos) return true;

    return false;
}

void FrameWindowAnalyzer::deriveSetupRanges(SetupGroup const& sg) {
    for (size_t j = 0; j < sg.count; j++) {
        std::map<std::vector<int>, std::vector<int>> byOthers;

        for (auto const& [leader, combo] : m_setupSurvivors) {
            std::vector<int> key;
            key.reserve(sg.count - 1);
            int mine = 0;
            for (size_t k = 0; k < sg.count; k++) {
                int const coord = k == 0 ? leader : combo[k - 1];
                if (k == j)
                    mine = coord;
                else
                    key.push_back(coord);
            }
            byOthers[key].push_back(mine);
        }

        int lo = std::numeric_limits<int>::max();
        int hi = 0;
        for (auto& entry : byOthers) {
            auto& values = entry.second;
            std::sort(values.begin(), values.end());
            int best = 0;
            int run = 0;
            for (size_t i = 0; i < values.size(); i++) {
                if (i > 0 && values[i] == values[i - 1]) continue;
                run = (i > 0 && values[i] == values[i - 1] + 1) ? run + 1 : 1;
                best = std::max(best, run);
            }
            if (best <= 0) continue;
            lo = std::min(lo, best);
            hi = std::max(hi, best);
        }

        size_t const idx = sg.first + j;
        if (hi <= 0 || idx >= m_setupRange.size()) continue;
        m_setupRange[idx] = {lo, hi};

        FWLOG(
            "[fw][setup] sample {}: window {}..{} depending on chain setup "
            "({} alignments)",
            idx + 1, lo, hi, m_setupSurvivors.size());
    }
}

// GucciBot (2026-12-21): a group's legs are done: its inputs' ranges, and the
// macro's own timing back. anticroom's original committed here, and so did
// GucciBot until now: when the recorded alignment died in its leg and another
// one lived, the closest of those became the macro's, for the rest of the run
// and, through finish(), for the player's macro after it, with nothing said
// outside the log. A count mustn't move a click. Nor did the spot need it: a
// macro that got through the capture pass plays there, and its recorded leg
// then dies only because the checkpoint came back a little different, which
// the click's own nominal leg reports; and one that died in the capture pass
// is the player's to fix. So the group's inputs are counted from where the
// macro has them, as every other input is.
void FrameWindowAnalyzer::endSetupGroup(SetupGroup const& sg) {
    this->deriveSetupRanges(sg);
    this->resetActions();

    if (m_setupSurvivors.empty()) {
        FWLOG("[fw][setup] group {}..{}: no joint alignment survives",
              sg.first + 1, sg.first + sg.count);
        return;
    }
    auto const off = [](std::pair<int, std::vector<int>> const& s) {
        int d = std::abs(s.first);
        for (int o : s.second) d += std::abs(o);
        return d;
    };
    auto const closest = std::min_element(
        m_setupSurvivors.begin(), m_setupSurvivors.end(),
        [&](auto const& a, auto const& b) { return off(a) < off(b); });
    std::string offsets = fmt::format("{:+d}", closest->first);
    for (int o : closest->second) offsets += fmt::format(" {:+d}", o);
    FWLOG(
        "[fw][setup] group {}..{}: {} alignment(s) survive, {}",
        sg.first + 1, sg.first + sg.count, m_setupSurvivors.size(),
        off(*closest) == 0
            ? std::string("the macro's own among them")
            : fmt::format("not the macro's own; the closest is [{}]", offsets));
}

void FrameWindowAnalyzer::beginClick() {
    m_desyncPending = false;
    // GucciBot (2026-12-27): noteHit.
    m_legHit = m_hits[0] = m_hits[1] = {};
    m_hitOff[0] = m_hitOff[1] = 1e9;
    // GucciBot (2026-11-10): Ship Steering's per-input state.
    m_steerSavedNeg = false;
    m_steerSavedPos = false;
    m_plainLow = 0;
    m_plainHigh = 0;
    m_steerCounted = 0;
    m_steerSaves = 0;
    m_haveSteeredMark = false;
    m_steerNominalDiverged = false;
    m_steerTried = false;
    m_steerRetimeDeath = UINT32_MAX;
    this->clearSteer();
    m_recorded = m_samples[m_index].frame;

    long const nRoom = this->negRoom(m_index);
    long const pRoom = this->posRoom(m_index);

    size_t const cai = m_samples[m_index].actionIndex;
    long actionRoom = static_cast<long>(m_recorded);
    if (size_t const prev =
            this->prevActionFor(cai, m_samples[m_index].player2);
        prev != NO_INDEX)
        actionRoom = static_cast<long>(m_recorded) -
                     static_cast<long>(m_originalFrames[prev]) - 1;

    // GucciBot (2026-10-23): with the 2-player fixes in a 2-player level, no
    // earlier than frame 1. The branch can't go below frame 0, and an action
    // plays the frame before its own, so a restore to frame 0 has already
    // played frame 0's: an input moved onto it never fires (the frame order
    // skips it, the old order stalled on it). Without them, as before.
    long const startRoom = this->dispatchesByFrame()
                               ? std::max<long>(0, static_cast<long>(m_recorded) - 1)
                               : static_cast<long>(m_recorded);
    m_maxNeg = std::clamp<int64_t>(
        m_sweep, 0,
        std::max<int64_t>(
            0, std::min<int64_t>({nRoom, actionRoom, startRoom})));
    m_maxPos = m_sweep;
    m_clamped = m_maxNeg < m_sweep;

    int64_t const branchSigned =
        static_cast<int64_t>(m_recorded) - m_maxNeg - 1;
    m_branchFrame = branchSigned > 0 ? static_cast<uint32_t>(branchSigned) : 0u;

    m_phase = Phase::Nominal;
    m_shift = 0;
    m_low = 0;
    m_high = 0;
    m_validCount = 0;
    m_hitMaxWindow = false;
    m_deadShifts.clear();
    m_bufferSurvivors = 0;
    m_bisect = false;
    m_scanning = false;
    m_islandSeed = 0;
    m_negCounting = true;
    m_posCounting = true;
    m_nominalDied = false;
    m_deadRun = 0;
    m_splitWindow = false;
    m_splitShift = 0;
    m_pathDiverged = false;
    m_forceFullSweep = false;
    m_fine = 1;
    cbf::Engine::get()->reset();
    m_entryActive = false;
    m_entryDone = false;
    m_entryOffset = 0;
    m_entryQueue.clear();
    m_coarseWindow = 0;
    m_coarseBufferSurvivors = 0;
    m_tickBuffered.clear();
    m_fineCrossedNeighbour = false;
    m_testActive = false;
    m_nominalTarget = 0;
    m_recoveryActive = false;
    // GucciBot (2026-10-23): Faster sub-tick search, nothing left from the
    // last input (a run that stopped in the middle of one too).
    this->clearSubtickSeed();

    FWLOG(
        "[fw][click {}/{}] frame={} p{} {} negRoom={} posRoom={} maxNeg={} "
        "maxPos={} branch={} clamped={}",
        m_index + 1, m_samples.size(), m_recorded,
        m_samples[m_index].player2 ? 2 : 1,
        m_samples[m_index].release ? "release" : "press", nRoom, pRoom,
        m_maxNeg, m_maxPos, m_branchFrame,
        m_clamped ? "earlier side" : "no");

    this->setCameraTarget(m_samples[m_index].position);

    m_stageId = Stage::Advance;
}

void FrameWindowAnalyzer::hardResetToStart() {
    auto bot = Bot::get();
    auto& pf = bot->practiceFix();

    this->releaseCheckpoint();
    pf.clearStoredFrames();
    pf.removeAll();
    if (auto* pl = PlayLayer::get(); pl) pl->resetLevel();
    bot->replaySystem().onReset(0);
    m_probeDied = false;
    m_noclipNextAdvance = true;
    m_pathDiverged = false;
    g_traceLastFrame = UINT32_MAX;
}

void FrameWindowAnalyzer::checkCaptureAgainstTrail(PlayLayer* pl,
                                                   uint32_t frame) {
    if (m_trailChecked || !pl || !pl->m_player1) return;

    auto const& trail = m_trailP1;
    if (trail.empty()) {
        m_trailChecked = true;
        return;
    }

    if (m_trailCursor >= trail.size()) return;
    while (m_trailCursor < trail.size() && trail[m_trailCursor].frame < frame)
        m_trailCursor++;
    if (m_trailCursor >= trail.size() || trail[m_trailCursor].frame != frame)
        return;

    auto const& rect = trail[m_trailCursor].rect;
    float const wantX = (rect.minX + rect.maxX) * 0.5f;
    float const wantY = (rect.minY + rect.maxY) * 0.5f;
    auto const got = pl->m_player1->getPosition();

    float const dx = got.x - wantX;
    float const dy = got.y - wantY;
    if (dx * dx + dy * dy <= TRAIL_TOLERANCE * TRAIL_TOLERANCE) return;

    m_trailChecked = true;
    m_trailDiverged = true;
    FWWARN(
        "[fw][capture] off the recorded path at frame {}: want "
        "({:.2f},{:.2f}) got ({:.2f},{:.2f}) d=({:.2f},{:.2f}), capture "
        "desynced",
        frame, wantX, wantY, got.x, got.y, dx, dy);
}

void FrameWindowAnalyzer::captureStateBytes(PlayLayer* pl) {
    // GucciBot (2026-10-29): its switch shows under Verbose log, and only
    // counts while that is on (Player state diff stayed on, out of sight).
    if (!m_verbose->inner() || !m_statePlayerDiff->inner() || !pl || !pl->m_player1) {
        m_snapP1.clear();
        return;
    }
    auto const* raw = reinterpret_cast<unsigned char const*>(pl->m_player1);
    m_snapP1.assign(raw, raw + PLAYER_BYTES);
}

namespace {
struct PlayerField {
    size_t m_offset;
    size_t m_size;
    char const* m_name;
};

// GucciBot (2026-12-22): a row whose field the newer GD 2.2091 bindings renamed
// (GB_G6_NEWER_BINDINGS, core/geode_compat.hpp: macOS and Android). offsetof
// can't take the old name there, so those builds take the field by its new one;
// the log prints the old name everywhere.
#if GB_G6_NEWER_BINDINGS
#define FW_FIELD(name, renamed) {offsetof(PlayerObject, renamed), sizeof(PlayerObject::renamed), #name}
#else
#define FW_FIELD(name, renamed) {offsetof(PlayerObject, name), sizeof(PlayerObject::name), #name}
#endif

static PlayerField const s_playerFields[] = {
        {offsetof(PlayerObject, m_wasTeleported), sizeof(PlayerObject::m_wasTeleported), "m_wasTeleported"},
        {offsetof(PlayerObject, m_fixGravityBug), sizeof(PlayerObject::m_fixGravityBug), "m_fixGravityBug"},
        {offsetof(PlayerObject, m_reverseSync), sizeof(PlayerObject::m_reverseSync), "m_reverseSync"},
        {offsetof(PlayerObject, m_yVelocityBeforeSlope), sizeof(PlayerObject::m_yVelocityBeforeSlope), "m_yVelocityBeforeSlope"},
        {offsetof(PlayerObject, m_dashX), sizeof(PlayerObject::m_dashX), "m_dashX"},
        {offsetof(PlayerObject, m_dashY), sizeof(PlayerObject::m_dashY), "m_dashY"},
        {offsetof(PlayerObject, m_dashAngle), sizeof(PlayerObject::m_dashAngle), "m_dashAngle"},
        {offsetof(PlayerObject, m_dashStartTime), sizeof(PlayerObject::m_dashStartTime), "m_dashStartTime"},
        {offsetof(PlayerObject, m_slopeStartTime), sizeof(PlayerObject::m_slopeStartTime), "m_slopeStartTime"},
        {offsetof(PlayerObject, m_justPlacedStreak), sizeof(PlayerObject::m_justPlacedStreak), "m_justPlacedStreak"},
        {offsetof(PlayerObject, m_lastCollisionBottom), sizeof(PlayerObject::m_lastCollisionBottom), "m_lastCollisionBottom"},
        {offsetof(PlayerObject, m_lastCollisionTop), sizeof(PlayerObject::m_lastCollisionTop), "m_lastCollisionTop"},
        {offsetof(PlayerObject, m_lastCollisionLeft), sizeof(PlayerObject::m_lastCollisionLeft), "m_lastCollisionLeft"},
        {offsetof(PlayerObject, m_lastCollisionRight), sizeof(PlayerObject::m_lastCollisionRight), "m_lastCollisionRight"},
        FW_FIELD(m_unk50C, m_prevCollisionBottom),
        FW_FIELD(m_unk510, m_prevCollisionTop),
        {offsetof(PlayerObject, m_slopeAngle), sizeof(PlayerObject::m_slopeAngle), "m_slopeAngle"},
        {offsetof(PlayerObject, m_slopeSlidingMaybeRotated), sizeof(PlayerObject::m_slopeSlidingMaybeRotated), "m_slopeSlidingMaybeRotated"},
        {offsetof(PlayerObject, m_quickCheckpointMode), sizeof(PlayerObject::m_quickCheckpointMode), "m_quickCheckpointMode"},
        {offsetof(PlayerObject, m_maybeSavedPlayerFrame), sizeof(PlayerObject::m_maybeSavedPlayerFrame), "m_maybeSavedPlayerFrame"},
        {offsetof(PlayerObject, m_scaleXRelated2), sizeof(PlayerObject::m_scaleXRelated2), "m_scaleXRelated2"},
        {offsetof(PlayerObject, m_groundYVelocity), sizeof(PlayerObject::m_groundYVelocity), "m_groundYVelocity"},
        {offsetof(PlayerObject, m_yVelocityRelated), sizeof(PlayerObject::m_yVelocityRelated), "m_yVelocityRelated"},
        {offsetof(PlayerObject, m_scaleXRelated3), sizeof(PlayerObject::m_scaleXRelated3), "m_scaleXRelated3"},
        {offsetof(PlayerObject, m_scaleXRelated4), sizeof(PlayerObject::m_scaleXRelated4), "m_scaleXRelated4"},
        {offsetof(PlayerObject, m_scaleXRelated5), sizeof(PlayerObject::m_scaleXRelated5), "m_scaleXRelated5"},
        {offsetof(PlayerObject, m_isCollidingWithSlope), sizeof(PlayerObject::m_isCollidingWithSlope), "m_isCollidingWithSlope"},
        {offsetof(PlayerObject, m_isBallRotating), sizeof(PlayerObject::m_isBallRotating), "m_isBallRotating"},
        FW_FIELD(m_unk669, m_noPotentialSlope),
        {offsetof(PlayerObject, m_collidingWithSlopeId), sizeof(PlayerObject::m_collidingWithSlopeId), "m_collidingWithSlopeId"},
        FW_FIELD(m_slopeFlipGravityRelated, m_slopeIsDownhill),
        {offsetof(PlayerObject, m_slopeAngleRadians), sizeof(PlayerObject::m_slopeAngleRadians), "m_slopeAngleRadians"},
        {offsetof(PlayerObject, m_rotationSpeed), sizeof(PlayerObject::m_rotationSpeed), "m_rotationSpeed"},
        {offsetof(PlayerObject, m_rotateSpeed), sizeof(PlayerObject::m_rotateSpeed), "m_rotateSpeed"},
        {offsetof(PlayerObject, m_isRotating), sizeof(PlayerObject::m_isRotating), "m_isRotating"},
        FW_FIELD(m_isBallRotating2, m_ballSpinning),
        {offsetof(PlayerObject, m_hasGlow), sizeof(PlayerObject::m_hasGlow), "m_hasGlow"},
        {offsetof(PlayerObject, m_isHidden), sizeof(PlayerObject::m_isHidden), "m_isHidden"},
        {offsetof(PlayerObject, m_speedMultiplier), sizeof(PlayerObject::m_speedMultiplier), "m_speedMultiplier"},
        {offsetof(PlayerObject, m_yStart), sizeof(PlayerObject::m_yStart), "m_yStart"},
        {offsetof(PlayerObject, m_gravity), sizeof(PlayerObject::m_gravity), "m_gravity"},
        {offsetof(PlayerObject, m_trailingParticleLife), sizeof(PlayerObject::m_trailingParticleLife), "m_trailingParticleLife"},
        {offsetof(PlayerObject, m_unk648), sizeof(PlayerObject::m_unk648), "m_unk648"},
        {offsetof(PlayerObject, m_gameModeChangedTime), sizeof(PlayerObject::m_gameModeChangedTime), "m_gameModeChangedTime"},
        FW_FIELD(m_padRingRelated, m_ringJumpedSincePress),
        {offsetof(PlayerObject, m_maybeReducedEffects), sizeof(PlayerObject::m_maybeReducedEffects), "m_maybeReducedEffects"},
        FW_FIELD(m_maybeIsFalling, m_hasStartedFalling),
        {offsetof(PlayerObject, m_shouldTryPlacingCheckpoint), sizeof(PlayerObject::m_shouldTryPlacingCheckpoint), "m_shouldTryPlacingCheckpoint"},
        {offsetof(PlayerObject, m_playEffects), sizeof(PlayerObject::m_playEffects), "m_playEffects"},
        {offsetof(PlayerObject, m_maybeCanRunIntoBlocks), sizeof(PlayerObject::m_maybeCanRunIntoBlocks), "m_maybeCanRunIntoBlocks"},
        {offsetof(PlayerObject, m_hasGroundParticles), sizeof(PlayerObject::m_hasGroundParticles), "m_hasGroundParticles"},
        {offsetof(PlayerObject, m_hasShipParticles), sizeof(PlayerObject::m_hasShipParticles), "m_hasShipParticles"},
        FW_FIELD(m_isOnGround3, m_landedSinceFlip),
        {offsetof(PlayerObject, m_checkpointTimeout), sizeof(PlayerObject::m_checkpointTimeout), "m_checkpointTimeout"},
        {offsetof(PlayerObject, m_lastCheckpointTime), sizeof(PlayerObject::m_lastCheckpointTime), "m_lastCheckpointTime"},
        {offsetof(PlayerObject, m_lastJumpTime), sizeof(PlayerObject::m_lastJumpTime), "m_lastJumpTime"},
        {offsetof(PlayerObject, m_lastFlipTime), sizeof(PlayerObject::m_lastFlipTime), "m_lastFlipTime"},
        {offsetof(PlayerObject, m_flashTime), sizeof(PlayerObject::m_flashTime), "m_flashTime"},
        {offsetof(PlayerObject, m_flashDuration), sizeof(PlayerObject::m_flashDuration), "m_flashDuration"},
        {offsetof(PlayerObject, m_flashDelay), sizeof(PlayerObject::m_flashDelay), "m_flashDelay"},
        {offsetof(PlayerObject, m_lastSpiderFlipTime), sizeof(PlayerObject::m_lastSpiderFlipTime), "m_lastSpiderFlipTime"},
        {offsetof(PlayerObject, m_unkBool5), sizeof(PlayerObject::m_unkBool5), "m_unkBool5"},
        {offsetof(PlayerObject, m_maybeIsVehicleGlowing), sizeof(PlayerObject::m_maybeIsVehicleGlowing), "m_maybeIsVehicleGlowing"},
        {offsetof(PlayerObject, m_switchWaveTrailColor), sizeof(PlayerObject::m_switchWaveTrailColor), "m_switchWaveTrailColor"},
        {offsetof(PlayerObject, m_practiceDeathEffect), sizeof(PlayerObject::m_practiceDeathEffect), "m_practiceDeathEffect"},
        {offsetof(PlayerObject, m_accelerationOrSpeed), sizeof(PlayerObject::m_accelerationOrSpeed), "m_accelerationOrSpeed"},
        {offsetof(PlayerObject, m_snapDistance), sizeof(PlayerObject::m_snapDistance), "m_snapDistance"},
        FW_FIELD(m_ringJumpRelated, m_usedRingThisStep),
        {offsetof(PlayerObject, m_onFlyCheckpointTries), sizeof(PlayerObject::m_onFlyCheckpointTries), "m_onFlyCheckpointTries"},
        FW_FIELD(m_maybeSpriteRelated, m_specialGroundHit),
        {offsetof(PlayerObject, m_useLandParticles0), sizeof(PlayerObject::m_useLandParticles0), "m_useLandParticles0"},
        {offsetof(PlayerObject, m_landParticlesAngle), sizeof(PlayerObject::m_landParticlesAngle), "m_landParticlesAngle"},
        FW_FIELD(m_landParticleRelatedY, m_landParticlesGravityY),
        {offsetof(PlayerObject, m_playerStreak), sizeof(PlayerObject::m_playerStreak), "m_playerStreak"},
        {offsetof(PlayerObject, m_streakStrokeWidth), sizeof(PlayerObject::m_streakStrokeWidth), "m_streakStrokeWidth"},
        {offsetof(PlayerObject, m_disableStreakTint), sizeof(PlayerObject::m_disableStreakTint), "m_disableStreakTint"},
        {offsetof(PlayerObject, m_alwaysShowStreak), sizeof(PlayerObject::m_alwaysShowStreak), "m_alwaysShowStreak"},
        {offsetof(PlayerObject, m_slopeRotation), sizeof(PlayerObject::m_slopeRotation), "m_slopeRotation"},
        {offsetof(PlayerObject, m_currentSlopeYVelocity), sizeof(PlayerObject::m_currentSlopeYVelocity), "m_currentSlopeYVelocity"},
        FW_FIELD(m_unk3d0, m_lastSlopeSnapY),
        FW_FIELD(m_blackOrbRelated, m_lastSlopeSnapOffset),
        FW_FIELD(m_unk3e0, m_lastSlopeSnapAtFarEdge),
        FW_FIELD(m_unk3e1, m_lastSlopeSnapAtNearEdge),
        {offsetof(PlayerObject, m_isAccelerating), sizeof(PlayerObject::m_isAccelerating), "m_isAccelerating"},
        {offsetof(PlayerObject, m_isCurrentSlopeTop), sizeof(PlayerObject::m_isCurrentSlopeTop), "m_isCurrentSlopeTop"},
        {offsetof(PlayerObject, m_collidedTopMinY), sizeof(PlayerObject::m_collidedTopMinY), "m_collidedTopMinY"},
        {offsetof(PlayerObject, m_collidedBottomMaxY), sizeof(PlayerObject::m_collidedBottomMaxY), "m_collidedBottomMaxY"},
        {offsetof(PlayerObject, m_collidedLeftMaxX), sizeof(PlayerObject::m_collidedLeftMaxX), "m_collidedLeftMaxX"},
        {offsetof(PlayerObject, m_collidedRightMinX), sizeof(PlayerObject::m_collidedRightMinX), "m_collidedRightMinX"},
        {offsetof(PlayerObject, m_fadeOutStreak), sizeof(PlayerObject::m_fadeOutStreak), "m_fadeOutStreak"},
        {offsetof(PlayerObject, m_canPlaceCheckpoint), sizeof(PlayerObject::m_canPlaceCheckpoint), "m_canPlaceCheckpoint"},
        {offsetof(PlayerObject, m_hasCustomGlowColor), sizeof(PlayerObject::m_hasCustomGlowColor), "m_hasCustomGlowColor"},
        {offsetof(PlayerObject, m_maybeIsColliding), sizeof(PlayerObject::m_maybeIsColliding), "m_maybeIsColliding"},
        {offsetof(PlayerObject, m_jumpBuffered), sizeof(PlayerObject::m_jumpBuffered), "m_jumpBuffered"},
        {offsetof(PlayerObject, m_stateRingJump), sizeof(PlayerObject::m_stateRingJump), "m_stateRingJump"},
        {offsetof(PlayerObject, m_wasJumpBuffered), sizeof(PlayerObject::m_wasJumpBuffered), "m_wasJumpBuffered"},
        {offsetof(PlayerObject, m_wasRobotJump), sizeof(PlayerObject::m_wasRobotJump), "m_wasRobotJump"},
        FW_FIELD(m_stateRingJump2, m_statePreJump),
        {offsetof(PlayerObject, m_touchedRing), sizeof(PlayerObject::m_touchedRing), "m_touchedRing"},
        {offsetof(PlayerObject, m_touchedCustomRing), sizeof(PlayerObject::m_touchedCustomRing), "m_touchedCustomRing"},
        {offsetof(PlayerObject, m_touchedGravityPortal), sizeof(PlayerObject::m_touchedGravityPortal), "m_touchedGravityPortal"},
        FW_FIELD(m_maybeTouchedBreakableBlock, m_brokeBlockSincePress),
        {offsetof(PlayerObject, m_touchedPad), sizeof(PlayerObject::m_touchedPad), "m_touchedPad"},
        {offsetof(PlayerObject, m_yVelocity), sizeof(PlayerObject::m_yVelocity), "m_yVelocity"},
        {offsetof(PlayerObject, m_fallSpeed), sizeof(PlayerObject::m_fallSpeed), "m_fallSpeed"},
        {offsetof(PlayerObject, m_isOnSlope), sizeof(PlayerObject::m_isOnSlope), "m_isOnSlope"},
        {offsetof(PlayerObject, m_wasOnSlope), sizeof(PlayerObject::m_wasOnSlope), "m_wasOnSlope"},
        {offsetof(PlayerObject, m_slopeVelocity), sizeof(PlayerObject::m_slopeVelocity), "m_slopeVelocity"},
        FW_FIELD(m_maybeUpsideDownSlope, m_slopeResnapped),
        {offsetof(PlayerObject, m_isShip), sizeof(PlayerObject::m_isShip), "m_isShip"},
        {offsetof(PlayerObject, m_isBird), sizeof(PlayerObject::m_isBird), "m_isBird"},
        {offsetof(PlayerObject, m_isBall), sizeof(PlayerObject::m_isBall), "m_isBall"},
        {offsetof(PlayerObject, m_isDart), sizeof(PlayerObject::m_isDart), "m_isDart"},
        {offsetof(PlayerObject, m_isRobot), sizeof(PlayerObject::m_isRobot), "m_isRobot"},
        {offsetof(PlayerObject, m_isSpider), sizeof(PlayerObject::m_isSpider), "m_isSpider"},
        {offsetof(PlayerObject, m_isUpsideDown), sizeof(PlayerObject::m_isUpsideDown), "m_isUpsideDown"},
        {offsetof(PlayerObject, m_isDead), sizeof(PlayerObject::m_isDead), "m_isDead"},
        {offsetof(PlayerObject, m_isOnGround), sizeof(PlayerObject::m_isOnGround), "m_isOnGround"},
        {offsetof(PlayerObject, m_isGoingLeft), sizeof(PlayerObject::m_isGoingLeft), "m_isGoingLeft"},
        {offsetof(PlayerObject, m_isSideways), sizeof(PlayerObject::m_isSideways), "m_isSideways"},
        {offsetof(PlayerObject, m_isSwing), sizeof(PlayerObject::m_isSwing), "m_isSwing"},
        FW_FIELD(m_reverseRelated, m_reverseCooldown),
        {offsetof(PlayerObject, m_maybeReverseSpeed), sizeof(PlayerObject::m_maybeReverseSpeed), "m_maybeReverseSpeed"},
        FW_FIELD(m_maybeReverseAcceleration, m_reverseSyncStep),
        FW_FIELD(m_xVelocityRelated2, m_ballRollSpeed),
        {offsetof(PlayerObject, m_isDashing), sizeof(PlayerObject::m_isDashing), "m_isDashing"},
        {offsetof(PlayerObject, m_dashFireFrame), sizeof(PlayerObject::m_dashFireFrame), "m_dashFireFrame"},
        {offsetof(PlayerObject, m_groundObjectMaterial), sizeof(PlayerObject::m_groundObjectMaterial), "m_groundObjectMaterial"},
        {offsetof(PlayerObject, m_vehicleSize), sizeof(PlayerObject::m_vehicleSize), "m_vehicleSize"},
        {offsetof(PlayerObject, m_playerSpeed), sizeof(PlayerObject::m_playerSpeed), "m_playerSpeed"},
        FW_FIELD(m_unkUnused3, m_lastRotation),
        FW_FIELD(m_isOnGround2, m_touchingGround),
        {offsetof(PlayerObject, m_lastLandTime), sizeof(PlayerObject::m_lastLandTime), "m_lastLandTime"},
        FW_FIELD(m_platformerVelocityRelated, m_decelerationRamp),
        FW_FIELD(m_maybeIsBoosted, m_isRising),
        FW_FIELD(m_scaleXRelatedTime, m_lastGroundXDeltaTime),
        {offsetof(PlayerObject, m_decreaseBoostSlide), sizeof(PlayerObject::m_decreaseBoostSlide), "m_decreaseBoostSlide"},
        {offsetof(PlayerObject, m_unkA29), sizeof(PlayerObject::m_unkA29), "m_unkA29"},
        {offsetof(PlayerObject, m_isLocked), sizeof(PlayerObject::m_isLocked), "m_isLocked"},
        {offsetof(PlayerObject, m_controlsDisabled), sizeof(PlayerObject::m_controlsDisabled), "m_controlsDisabled"},
        {offsetof(PlayerObject, m_hasEverJumped), sizeof(PlayerObject::m_hasEverJumped), "m_hasEverJumped"},
        {offsetof(PlayerObject, m_hasEverHitRing), sizeof(PlayerObject::m_hasEverHitRing), "m_hasEverHitRing"},
        {offsetof(PlayerObject, m_isSecondPlayer), sizeof(PlayerObject::m_isSecondPlayer), "m_isSecondPlayer"},
        {offsetof(PlayerObject, m_unkA99), sizeof(PlayerObject::m_unkA99), "m_unkA99"},
        {offsetof(PlayerObject, m_totalTime), sizeof(PlayerObject::m_totalTime), "m_totalTime"},
        {offsetof(PlayerObject, m_isBeingSpawnedByDualPortal), sizeof(PlayerObject::m_isBeingSpawnedByDualPortal), "m_isBeingSpawnedByDualPortal"},
        {offsetof(PlayerObject, m_audioScale), sizeof(PlayerObject::m_audioScale), "m_audioScale"},
        {offsetof(PlayerObject, m_unkAngle1), sizeof(PlayerObject::m_unkAngle1), "m_unkAngle1"},
        FW_FIELD(m_yVelocityRelated3, m_diagonalYStep),
        {offsetof(PlayerObject, m_defaultMiniIcon), sizeof(PlayerObject::m_defaultMiniIcon), "m_defaultMiniIcon"},
        {offsetof(PlayerObject, m_swapColors), sizeof(PlayerObject::m_swapColors), "m_swapColors"},
        {offsetof(PlayerObject, m_switchDashFireColor), sizeof(PlayerObject::m_switchDashFireColor), "m_switchDashFireColor"},
        {offsetof(PlayerObject, m_followRelated), sizeof(PlayerObject::m_followRelated), "m_followRelated"},
        FW_FIELD(m_unk838, m_followSampleTimer),
        {offsetof(PlayerObject, m_stateOnGround), sizeof(PlayerObject::m_stateOnGround), "m_stateOnGround"},
        {offsetof(PlayerObject, m_stateBoostX), sizeof(PlayerObject::m_stateBoostX), "m_stateBoostX"},
        {offsetof(PlayerObject, m_stateBoostY), sizeof(PlayerObject::m_stateBoostY), "m_stateBoostY"},
        FW_FIELD(m_maybeStateForce2, m_stateNoWallPush),
        {offsetof(PlayerObject, m_stateScale), sizeof(PlayerObject::m_stateScale), "m_stateScale"},
        {offsetof(PlayerObject, m_platformerXVelocity), sizeof(PlayerObject::m_platformerXVelocity), "m_platformerXVelocity"},
        {offsetof(PlayerObject, m_holdingRight), sizeof(PlayerObject::m_holdingRight), "m_holdingRight"},
        {offsetof(PlayerObject, m_holdingLeft), sizeof(PlayerObject::m_holdingLeft), "m_holdingLeft"},
        {offsetof(PlayerObject, m_leftPressedFirst), sizeof(PlayerObject::m_leftPressedFirst), "m_leftPressedFirst"},
        FW_FIELD(m_scaleXRelated, m_platformXMove),
        FW_FIELD(m_maybeHasStopped, m_hasPlatformMomentum),
        FW_FIELD(m_xVelocityRelated, m_platformMomentum),
        FW_FIELD(m_maybeGoingCorrectSlopeDirection, m_forcedSlopeSlide),
        {offsetof(PlayerObject, m_isSliding), sizeof(PlayerObject::m_isSliding), "m_isSliding"},
        FW_FIELD(m_maybeSlopeForce, m_slopeSpeedBonus),
        {offsetof(PlayerObject, m_isOnIce), sizeof(PlayerObject::m_isOnIce), "m_isOnIce"},
        FW_FIELD(m_physDeltaRelated, m_platformRideTime),
        FW_FIELD(m_isOnGround4, m_wasTouchingGround),
        FW_FIELD(m_maybeSlidingTime, m_slopeJumpCount),
        FW_FIELD(m_maybeSlidingStartTime, m_slopeJumpResetTime),
        {offsetof(PlayerObject, m_changedDirectionsTime), sizeof(PlayerObject::m_changedDirectionsTime), "m_changedDirectionsTime"},
        {offsetof(PlayerObject, m_slopeEndTime), sizeof(PlayerObject::m_slopeEndTime), "m_slopeEndTime"},
        {offsetof(PlayerObject, m_isMoving), sizeof(PlayerObject::m_isMoving), "m_isMoving"},
        FW_FIELD(m_platformerMovingLeft, m_forcedSlideLeft),
        FW_FIELD(m_platformerMovingRight, m_forcedSlideRight),
        FW_FIELD(m_isSlidingRight, m_lastSlideLeft),
        FW_FIELD(m_maybeChangedDirectionAngle, m_slideSlopeAngle),
        {offsetof(PlayerObject, m_unkUnused2), sizeof(PlayerObject::m_unkUnused2), "m_unkUnused2"},
        {offsetof(PlayerObject, m_isPlatformer), sizeof(PlayerObject::m_isPlatformer), "m_isPlatformer"},
        {offsetof(PlayerObject, m_stateNoAutoJump), sizeof(PlayerObject::m_stateNoAutoJump), "m_stateNoAutoJump"},
        {offsetof(PlayerObject, m_stateDartSlide), sizeof(PlayerObject::m_stateDartSlide), "m_stateDartSlide"},
        {offsetof(PlayerObject, m_stateHitHead), sizeof(PlayerObject::m_stateHitHead), "m_stateHitHead"},
        {offsetof(PlayerObject, m_stateFlipGravity), sizeof(PlayerObject::m_stateFlipGravity), "m_stateFlipGravity"},
        {offsetof(PlayerObject, m_gravityMod), sizeof(PlayerObject::m_gravityMod), "m_gravityMod"},
        {offsetof(PlayerObject, m_stateForce), sizeof(PlayerObject::m_stateForce), "m_stateForce"},
        {offsetof(PlayerObject, m_affectedByForces), sizeof(PlayerObject::m_affectedByForces), "m_affectedByForces"},
        {offsetof(PlayerObject, m_playerSpeedAC), sizeof(PlayerObject::m_playerSpeedAC), "m_playerSpeedAC"},
        {offsetof(PlayerObject, m_fixRobotJump), sizeof(PlayerObject::m_fixRobotJump), "m_fixRobotJump"},
        {offsetof(PlayerObject, m_inputsLocked), sizeof(PlayerObject::m_inputsLocked), "m_inputsLocked"},
        {offsetof(PlayerObject, m_gv0123), sizeof(PlayerObject::m_gv0123), "m_gv0123"},
        {offsetof(PlayerObject, m_iconRequestID), sizeof(PlayerObject::m_iconRequestID), "m_iconRequestID"},
        {offsetof(PlayerObject, m_unkUnused), sizeof(PlayerObject::m_unkUnused), "m_unkUnused"},
        {offsetof(PlayerObject, m_isOutOfBounds), sizeof(PlayerObject::m_isOutOfBounds), "m_isOutOfBounds"},
        {offsetof(PlayerObject, m_fallStartY), sizeof(PlayerObject::m_fallStartY), "m_fallStartY"},
        {offsetof(PlayerObject, m_disablePlayerSqueeze), sizeof(PlayerObject::m_disablePlayerSqueeze), "m_disablePlayerSqueeze"},
        {offsetof(PlayerObject, m_robotAnimation1Enabled), sizeof(PlayerObject::m_robotAnimation1Enabled), "m_robotAnimation1Enabled"},
        {offsetof(PlayerObject, m_robotAnimation2Enabled), sizeof(PlayerObject::m_robotAnimation2Enabled), "m_robotAnimation2Enabled"},
        {offsetof(PlayerObject, m_spiderAnimationEnabled), sizeof(PlayerObject::m_spiderAnimationEnabled), "m_spiderAnimationEnabled"},
        {offsetof(PlayerObject, m_ignoreDamage), sizeof(PlayerObject::m_ignoreDamage), "m_ignoreDamage"},
        {offsetof(PlayerObject, m_enable22Changes), sizeof(PlayerObject::m_enable22Changes), "m_enable22Changes"},
        {offsetof(PlayerObject, m_enableImpulseFix), sizeof(PlayerObject::m_enableImpulseFix), "m_enableImpulseFix"},
};



std::string describePlayerBytes(size_t begin, size_t end) {
    std::string out;
    for (auto const& f : s_playerFields) {
        if (f.m_offset >= end || f.m_offset + f.m_size <= begin) continue;
        if (!out.empty()) out += ", ";
        out += f.m_name;
    }
    return out.empty() ? std::string("<unnamed/padding>") : out;
}
}  // namespace

namespace gucci {
std::vector<std::string> fwPlayerFieldDump(PlayerObject* p) {
    std::vector<std::string> out;
    if (!p) return out;
    auto const* base = reinterpret_cast<uint8_t const*>(p);
    for (auto const& f : s_playerFields) {
        std::string hex;
        for (size_t i = 0; i < f.m_size && i < 16; i++)
            hex += fmt::format("{:02x}", base[f.m_offset + i]);
        out.push_back(fmt::format("{}={}", f.m_name, hex));
    }
    return out;
}
}  // namespace gucci

void FrameWindowAnalyzer::reportStateDiff(PlayLayer* pl) {
    if (m_snapP1.size() != PLAYER_BYTES || !pl || !pl->m_player1) return;

    auto const* raw = reinterpret_cast<unsigned char const*>(pl->m_player1);

    struct Region {
        size_t m_begin;
        size_t m_end;
    };
    static Region const benign[] = {
        {0x10, 0x18},
        {offsetof(PlayerObject, m_objectRect),
         offsetof(PlayerObject, m_objectRect) + sizeof(cocos2d::CCRect)},
        {offsetof(PlayerObject, m_isObjectRectDirty),
         offsetof(PlayerObject, m_isOrientedBoxDirty) + 1},
        {offsetof(PlayerObject, m_sTransform),
         offsetof(PlayerObject, m_sTransform) +
             sizeof(cocos2d::CCAffineTransform)},
        {offsetof(PlayerObject, m_bTransformDirty),
         offsetof(PlayerObject, m_bTransformDirty) + 1},
    };

    auto isBenign = [](size_t begin, size_t end) {
        for (auto const& r : benign)
            if (begin >= r.m_begin && end <= r.m_end) return true;
        return false;
    };

    size_t i = 0x10;
    int runs = 0;
    int realRuns = 0;
    std::string out;
    while (i < PLAYER_BYTES) {
        if (raw[i] == m_snapP1[i]) {
            i++;
            continue;
        }
        size_t const start = i;
        while (i < PLAYER_BYTES && raw[i] != m_snapP1[i]) i++;
        runs++;
        if (isBenign(start, i)) continue;
        if (++realRuns <= 24)
            out += fmt::format("\n    +0x{:x}..0x{:x} ({} bytes) -> {}",
                               start, i - 1, i - start,
                               describePlayerBytes(start, i));
    }

    m_stateDiffRestores++;
    if (realRuns == 0) {
        if (runs > 0) m_stateDiffCachedOnly++;
        return;
    }

    m_stateDiffReal++;
    FWFILEWARN(
        "[fw][statediff] click {}: {} differing run(s) in PlayerObject after "
        "restore, outside cached fields{}{}",
        m_index + 1, realRuns, out,
        realRuns > 24 ? "\n    (truncated)" : "");
}

// GucciBot (2026-11-09): a restore is a resetLevel, and outside practice mode
// resetLevel clears PlayLayer::m_damageVerified, which re-arms GD's anticheat
// spike. Until GD's own destroyPlayer has had the spike, every collision pass
// returns before PlayerObject::postCollision, where GD launches the player off
// a slope -- so a leg that leaves a slope in its first few ticks after the
// restore plays differently from the capture, which ran with the spike long
// settled. KOCMOC's ship press at 10440 was written off as desynced for this:
// restored to 10425, the ship left a ceiling slope at 10427 and got no launch.
// Handing GD the spike once, before anything is stepped, is how Absense's
// pathfinder rewinds (AbsensePathfinder::settleAnticheatSpike): destroyPlayer
// with the spike only sets the flag, and never kills.
void FrameWindowAnalyzer::settleAnticheatSpike() {
    auto* pl = PlayLayer::get();
    if (!pl || !pl->m_anticheatSpike || !pl->m_player1 || pl->m_player1->m_isDead) return;
    if (pl->m_damageVerified) return;  // practice mode, or nothing re-armed it
    pl->destroyPlayer(pl->m_player1, pl->m_anticheatSpike);
    FWLOG("[fw][restore] handed GD its anticheat spike (damage verified={})",
          pl->m_damageVerified);
}

void FrameWindowAnalyzer::reassertHeldButtons(uint32_t frame) {
    auto* pl = PlayLayer::get();
    if (!pl) return;

    auto reapply = [](PlayerObject* p, SavedPlayerCheckpoint const& cp) {
        if (!p) return;
        p->m_jumpBuffered = cp.m_jumpBuffered;
        p->m_wasJumpBuffered = cp.m_wasJumpBuffered;
        p->m_stateJumpBuffered = cp.m_stateJumpBuffered;
        p->m_holdingButtons = cp.m_holdingButtons;

        p->m_stateRingJump = cp.m_stateRingJump;
        p->m_stateRingJump2 = cp.m_stateRingJump2;

        p->m_isDashing = cp.m_isDashing;
        p->m_dashX = cp.m_dashX;
        p->m_dashY = cp.m_dashY;
        p->m_dashAngle = cp.m_dashAngle;
        p->m_dashStartTime = cp.m_dashStartTime;
        p->m_dashRing = cp.m_dashRing;
        p->m_yVelocity = cp.m_yVelocity;

        p->m_touchedPad = cp.m_touchedPad;
        p->m_wasRobotJump = cp.m_wasRobotJump;
    };

    reapply(pl->m_player1, m_saved.m_player1);
    reapply(pl->m_player2, m_saved.m_player2);

    this->reportStateDiff(pl);

    FWLOG(
        "[fw][restore] re-applied hold state at frame {} (p1 jumpBuffered={} "
        "dashing={})",
        frame, m_saved.m_player1.m_jumpBuffered, m_saved.m_player1.m_isDashing);
}

bool FrameWindowAnalyzer::restoreToBranch() {
    ScopeTimer timer{m_restoreNanos};
    m_restoreCount++;

    auto bot = Bot::get();
    auto& updater = bot->updater();
    auto& pf = bot->practiceFix();

    auto* plBefore = PlayLayer::get();
    float const bx = plBefore && plBefore->m_player1
                         ? plBefore->m_player1->getPositionX() : -1.f;
    float const by = plBefore && plBefore->m_player1
                         ? plBefore->m_player1->getPositionY() : -1.f;
    uint32_t const bf = updater.getFrame();

    m_probeDied = false;
    g_traceLastFrame = UINT32_MAX;
    m_restoring = true;
    pf.resetWithState(m_saved);
    m_restoring = false;
    bot->replaySystem().onReset(updater.getFrame());
    this->settleAnticheatSpike();
    this->reassertHeldButtons(updater.getFrame());

    if (auto* pS = PlayLayer::get(); pS && pS->m_player1)
        logPlayerState("post-restore", pS->m_player1);

    if (auto* plAfter = PlayLayer::get(); plAfter && plAfter->m_player1) {
        FWLOG("[fw][restore] frame {}->{} (want {}) pos ({:.1f},{:.1f})->"
              "({:.1f},{:.1f}) want ({:.1f},{:.1f}) yvel={:.3f}",
              bf, updater.getFrame(), m_saved.m_frameOffset, bx, by,
              plAfter->m_player1->getPositionX(),
              plAfter->m_player1->getPositionY(),
              m_saved.m_player1.m_ccPosition.x, m_saved.m_player1.m_ccPosition.y,
              plAfter->m_player1->m_yVelocity);
    }

    if (updater.getFrame() != m_saved.m_frameOffset) {
        FWLOG(
            "[fw][restore] FAILED: frame {}, checkpoint says {}, forced-state "
            "branch bypassed",
            updater.getFrame(), m_saved.m_frameOffset);
        m_restoreFailed = true;
        return false;
    }

    if (auto* pl = PlayLayer::get(); pl && pl->m_player1) {
        auto const want = m_saved.m_player1.m_ccPosition;
        auto const got = pl->m_player1->getPosition();
        float const dx = got.x - want.x;
        float const dy = got.y - want.y;
        if (std::fabs(dx) > POSITION_EPSILON ||
            std::fabs(dy) > POSITION_EPSILON) {
            FWWARN(
                "[fw][restore] pos ({:.4f},{:.4f}) want ({:.4f},{:.4f}) "
                "d=({:.4f},{:.4f}) at frame {}",
                got.x, got.y, want.x, want.y, dx, dy, m_saved.m_frameOffset);
        }
    }

    if (auto* pl = PlayLayer::get(); pl && pl->m_playerDied) {
        FWLOG("[fw][restore] FAILED: player still dead after restore at {}",
              m_saved.m_frameOffset);
        m_restoreFailed = true;
        return false;
    }

    return true;
}

bool FrameWindowAnalyzer::bufferShiftValid(int64_t shift) const {
    size_t const ai = m_samples[m_index].actionIndex;

    int tickShift = shift;
    double fraction = 0.0;
    this->splitSlots(shift, tickShift, fraction);

    int64_t const shifted = static_cast<int64_t>(m_recorded) + tickShift;

    if (shifted < 0) return false;

    bool const p2 = m_samples[m_index].player2;
    if (size_t const prev = this->prevActionFor(ai, p2);
        prev != NO_INDEX &&
        shifted <= static_cast<int64_t>(m_originalFrames[prev]))
        return false;
    // GucciBot (2026-11-16): past the rest of a same-tick click, which moves
    // with it (groupTickPresses); `ai` itself without one.
    if (size_t const next = this->nextActionFor(this->tickLastOf(ai), p2);
        next != NO_INDEX &&
        shifted >= static_cast<int64_t>(m_originalFrames[next]))
        return false;

    if (size_t const rel = this->pairedReleaseFor(ai); rel != NO_INDEX) {
        int64_t const relShifted =
            static_cast<int64_t>(m_originalFrames[rel]) + tickShift;
        if (size_t const after = this->nextActionFor(rel, p2);
            after != NO_INDEX &&
            relShifted >= static_cast<int64_t>(m_originalFrames[after]))
            return false;
    }

    // GucciBot (2026-10-23): the other half of a pair (pairDualClicks) moves
    // with it, so its own neighbors under its flag are checked the same way.
    if (size_t const partner = this->partnerOf(ai); partner != NO_INDEX) {
        bool const pp2 =
            Bot::get()->replaySystem().m_actionAtom.m_actions[partner].m_player2;
        if (size_t const prev = this->prevActionFor(partner, pp2);
            prev != NO_INDEX &&
            shifted <= static_cast<int64_t>(m_originalFrames[prev]))
            return false;
        // GucciBot (2026-11-16): past the halves of the rest of its same-tick
        // click (groupTickPresses) too, and up to the half of the click's own
        // release; the same as before without one.
        size_t partnerLast = partner;
        if (size_t const lastHalf = this->partnerOf(this->tickLastOf(ai));
            lastHalf != NO_INDEX && lastHalf > partnerLast)
            partnerLast = lastHalf;
        if (size_t const next = this->nextActionFor(partnerLast, pp2);
            next != NO_INDEX &&
            shifted >= static_cast<int64_t>(m_originalFrames[next]))
            return false;
        size_t const relHalf = this->partnerOf(this->pairedReleaseFor(ai));
        if (size_t const rel = relHalf != NO_INDEX ? relHalf : this->pairedReleaseFor(partner);
            rel != NO_INDEX) {
            int64_t const relShifted =
                static_cast<int64_t>(m_originalFrames[rel]) + tickShift;
            if (size_t const after = this->nextActionFor(rel, pp2);
                after != NO_INDEX &&
                relShifted >= static_cast<int64_t>(m_originalFrames[after]))
                return false;
        }
    }

    // GucciBot (2026-10-23): and when an action this test leaves where it is
    // sits between the two halves of the input, or of its release, in the
    // macro (an import that writes a tick's clicks one flag at a time: P1
    // release, P1 press, P2 release, P2 press), the halves share its frame,
    // and moved off it one half passes it whichever way they go. Only a shift
    // within the frame keeps the macro in order then. The dependent pass's
    // room has the same rule (startDependentPoint). NO_INDEX without pairs.
    if (tickShift != 0) {
        size_t const rel = this->pairedReleaseFor(ai);
        size_t const halfAi = this->partnerOf(ai);
        size_t const halfRel = this->partnerOf(rel);
        auto const moves = [&](size_t k) {
            return k == ai || k == rel || k == halfAi || k == halfRel ||
                   this->inClickTick(k, ai);  // GucciBot (2026-11-16)
        };
        for (size_t const x : {ai, rel}) {
            size_t const other = this->partnerOf(x);
            if (other == NO_INDEX) continue;
            for (size_t k = std::min(x, other) + 1; k < std::max(x, other); k++)
                if (!moves(k)) return false;
        }
    }
    return true;
}

void FrameWindowAnalyzer::beginShift(int64_t shift, ShiftMode mode) {
    auto& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;

    if (m_fine > 1 && shift != 0) m_fineLegs++;

    cbf::Engine::get()->reset();
    m_releaseFrame = -1;
    this->restoreOffsets();
    // GucciBot (2026-11-10): Ship Steering. Only a steer leg keeps the steer
    // state beginSteerLeg set up; a Retime leg starts a new shift.
    if (mode != ShiftMode::Steer) this->clearSteer();
    if (mode == ShiftMode::Retime) {
        m_steerTried = false;
        m_steerRetimeDeath = UINT32_MAX;
    }

    if (!this->restoreToBranch()) return;
    this->openTrailLeg();  // GucciBot (2026-10-23): a leg starts, for the Leg Trail

    size_t const ai = m_samples[m_index].actionIndex;

    int tickShift = shift;
    double fraction = 0.0;
    this->splitSlots(shift, tickShift, fraction);

    int64_t shifted =
        static_cast<int64_t>(m_recorded) + m_entryOffset + tickShift;

    bool const thisP2 = m_samples[m_index].player2;

    // GucciBot (2026-11-09): sub-tick legs run Retime first and Buffer after
    // a dead Retime leg (concludeShift), as the whole-frame legs do. Taken
    // from Antic's Counter beta.15/beta.16's behavior on KOCMOC (its logs:
    // every sub-tick slot runs mode=retime with the whole tail at the same
    // fraction, then mode=buffer when that dies; no source). anticroom's
    // slc-count source, which this was ported from, forced every sub-tick
    // leg into Buffer. Nigel's call, 2026-11-09. A sub-tick Buffer leg still
    // runs when it crosses a neighbouring input, with the warning, as before.
    if (m_fine > 1 && mode == ShiftMode::Buffer) {
        // GucciBot (2026-10-23): not for Faster sub-tick search's test of the
        // tick past the edge (only ever run with the switch on). That leg is
        // outside the window: when it dies, as it should, it adds nothing to
        // it, and when it survives the side is searched the usual way, whose
        // legs warn for themselves. On the later side the usual search seldom
        // reaches that tick, so the warning only set the two runs' logs apart.
        if (shift != 0 && !(m_seedLeg && m_seedOuterStep) &&
            !this->bufferShiftValid(shift)) {
            m_fineCrossedNeighbour = true;
            FWLOG(
                "[fw][leg {}] click {} slot={:+d} crosses a neighbouring "
                "input, window may overrun it",
                m_legCounter + 1, m_index + 1, shift);
        }
    }

    m_shiftMode = mode;
    m_tailArm.clear();
    if (mode == ShiftMode::Retime) {
        m_bufferTried = false;
        for (size_t k = 0; k < actions.size(); k++) {
            int64_t moved = static_cast<int64_t>(m_originalFrames[k]);
            moved += this->entryShift(k);  // GucciBot (2026-10-23): the 2-player fixes
            // GucciBot (2026-10-23): the input and the rest of its player's;
            // both flags' with pairs (inRetimeTail).
            bool const tail = this->inRetimeTail(k, ai, thisP2);
            if (tail) moved += tickShift;
            moved = std::max<int64_t>(moved, 0);
            actions[k].m_frame = static_cast<uint64_t>(moved);
            if (tail && moved != shifted) m_tailArm.push_back(moved);
        }
    } else if (mode == ShiftMode::Steer) {
        // GucciBot (2026-11-10): Ship Steering. The click (the input and its
        // own release; 2026-11-16, before that the whole tail up to react)
        // moves as Retime places it; the rest of the tail is gated, placed
        // at max(recorded, react) so the actions stay in frame order, and
        // played only after a handback, on its recorded frame.
        int64_t const react = static_cast<int64_t>(m_steer.react);
        size_t const steerRel = this->pairedReleaseFor(ai);
        m_steer.gate.assign(actions.size(), 0);
        for (size_t k = 0; k < actions.size(); k++) {
            int64_t moved = static_cast<int64_t>(m_originalFrames[k]);
            moved += this->entryShift(k);
            if (this->inRetimeTail(k, ai, thisP2)) {
                if (this->inSteerClick(k, ai, steerRel) && moved + tickShift < react) {
                    moved += tickShift;
                } else {
                    moved = std::max(moved, react);
                    m_steer.gate[k] = 1;
                }
            }
            actions[k].m_frame = static_cast<uint64_t>(std::max<int64_t>(moved, 0));
        }
        // The last hold change before react on the measured player's side:
        // the dwell counts from it.
        m_steer.lastChange = 0;
        for (size_t k = 0; k < actions.size(); k++)
            if (!m_steer.gate[k] && isMeasurableInput(actions[k]) && this->movesWith(k, thisP2) &&
                actions[k].m_frame < m_steer.react)
                m_steer.lastChange = std::max<uint32_t>(m_steer.lastChange, static_cast<uint32_t>(actions[k].m_frame));
    } else {
        for (size_t k = 0; k < actions.size(); k++) {
            int64_t moved = static_cast<int64_t>(m_originalFrames[k]);
            moved += this->entryShift(k);  // GucciBot (2026-10-23): the 2-player fixes
            actions[k].m_frame =
                static_cast<uint64_t>(std::max<int64_t>(moved, 0));
        }
        actions[ai].m_frame =
            static_cast<uint64_t>(std::max<int64_t>(shifted, 0));
        this->followPartner(ai);  // GucciBot (2026-10-23): the 2-player fixes
        if (size_t const rel = this->pairedReleaseFor(ai); rel != NO_INDEX) {
            int64_t relMoved =
                static_cast<int64_t>(m_originalFrames[rel]) + tickShift;
            relMoved += this->entryShift(rel);  // GucciBot (2026-10-23): the 2-player fixes
            relMoved = std::max<int64_t>(relMoved, 0);
            actions[rel].m_frame = static_cast<uint64_t>(relMoved);
            this->followPartner(rel);  // GucciBot (2026-10-23): the 2-player fixes
            m_releaseFrame = relMoved;
        }
    }

    if (m_subtickMacro && m_fine > 1) {
        shifted = this->placeSubtick(ai, shift, m_entryOffset);
        fraction = scbf::offsetOf(actions[ai]);
        if (mode == ShiftMode::Retime) {
            // GucciBot (2026-11-09): a sub-tick Retime leg moves the whole
            // tail by the same slots, each from its own recorded offset.
            for (size_t k = 0; k < actions.size(); k++)
                if (k != ai && this->inRetimeTail(k, ai, thisP2))
                    this->placeSubtick(k, shift, this->entryShift(k));
        } else if (size_t const rel = this->pairedReleaseFor(ai); rel != NO_INDEX) {
            int64_t const relEntry =
                m_entryActive && rel >= m_entryPrevAi ? m_entryOffset : 0;
            m_releaseFrame = this->placeSubtick(rel, shift, relEntry);
        }
    }

    int64_t const reach =
        this->legReach(ai, shifted, this->pairedReleaseFor(ai), m_pastNext);

    if (fraction > 0.0 && !m_subtickMacro) {
        auto* eng = cbf::Engine::get();
        // GucciBot (2026-10-23): -1 (any input) but with the 2-player fixes.
        int const armFor = this->cbfArmPlayer();
        eng->arm(static_cast<uint32_t>(std::max<int64_t>(shifted, 0)), fraction,
                 armFor);
        if (mode == ShiftMode::Retime) {
            // GucciBot (2026-11-09): the tail's ticks for its own player only.
            int const tailFor = this->tailArmPlayer();
            for (int64_t f : m_tailArm)
                eng->arm(static_cast<uint32_t>(f), fraction, tailFor);
        } else if (m_releaseFrame >= 0 && m_releaseFrame != shifted) {
            eng->arm(static_cast<uint32_t>(m_releaseFrame), fraction, armFor);
        }
    }

    this->syncDispatch(true);  // GucciBot (2026-10-23): the 2-player fixes

    m_pathDiverged = false;
    g_traceLastFrame = UINT32_MAX;
    m_shift = shift;
    m_legPressFrame = static_cast<uint32_t>(std::max<int64_t>(shifted, 0));
    m_legPressBuffered = false;
    m_legPressSeen = false;
    m_testTarget = static_cast<uint32_t>(std::max<int64_t>(shifted + reach, 0));
    // GucciBot (2026-11-10): a steer leg ends at its own target (2026-11-16:
    // the next click's leg end, past the handback; before, the dead Retime
    // leg's end).
    if (mode == ShiftMode::Steer) m_testTarget = m_steer.target;
    // GucciBot (2026-10-23): where the nominal leg ends (captureDeathInSpan).
    if (shift == 0) m_nominalTarget = m_testTarget;
    m_testActive = true;
    m_stageId = Stage::Probe;
    m_legCounter++;
    // GucciBot (2026-10-23): a sub-tick leg, counted for the log.
    if (m_fine > 1) {
        m_fineLegsClick++;
        m_fineLegsRun++;
    }

    FWLOG(
        "[fw][leg {}] click {} slot={:+d} -> tick{:+d} @ {:.4f} of the tick, "
        "release={} tail={} @ {:.4f}, reach={} target={} from={} mode={} "
        "slots={}",
        m_legCounter, m_index + 1, shift, tickShift, fraction, m_releaseFrame,
        m_tailArm.size(), fraction, reach,
        m_testTarget, Bot::get()->updater().getFrame(),
        mode == ShiftMode::Retime ? "retime" : mode == ShiftMode::Steer ? "steer" : "buffer",
        std::max<int64_t>(1, m_fine));
}

void FrameWindowAnalyzer::concludeShift(bool survived) {
    auto& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;


    if (m_legPressSeen && m_legPressFrame != UINT32_MAX)
        m_tickBuffered[m_legPressFrame] = m_legPressBuffered;

    FWLOG(
        "[fw][leg {}] click {} shift={:+d} survived={} at frame={} recovery={} "
        "press={} split={} ground={} yvel={:.4f} end={}",
        m_legCounter, m_index + 1, m_shift, survived,
        Bot::get()->updater().getFrame(), m_recoveryActive,
        m_legPressSeen ? m_legPressFrame : UINT32_MAX,
        m_legPressSeen ? (m_legPressBuffered ? 0 : 1) : -1,
        m_legPressSeen ? (m_legPressOnGround ? 1 : 0) : -1,
        m_legPressSeen ? m_legPressYVel : 0.0, m_testTarget);

    for (size_t i = 0; i < actions.size(); i++)
        actions[i].m_frame = m_originalFrames[i];
    this->restoreOffsets();
    this->syncDispatch();  // GucciBot (2026-10-23): the 2-player fixes

    m_testActive = false;

    // GucciBot (2026-11-10): Ship Steering. A steer leg's verdict: saved goes
    // on to the next shift; lost is the shift's dead verdict, except when it
    // ran straight after Retime (the side already had a save), where the
    // shift's usual Buffer and recovery legs still get their turn.
    bool const wasSteer = m_shiftMode == ShiftMode::Steer;
    if (wasSteer) {
        bool const saved = survived && !m_steer.lost;
        uint32_t const at = Bot::get()->updater().getFrame();
        if (saved) {
            m_steerTot.saved++;
            FWLOG("[fw][steer][saved] click {} shift={:+d} frame={} end={} target={} handedBack={} h={} taps={} ticks={}",
                  m_index + 1, m_shift, at, m_steer.end, m_steer.target, m_steer.handedBack ? 1 : 0,
                  m_steer.handedBack ? static_cast<int64_t>(m_steer.handback) : -1, m_steer.taps, m_steer.ticks);
        } else {
            m_steerTot.lost++;
            FWLOG("[fw][steer][lost] click {} shift={:+d} frame={} killer={} handedBack={} taps={} ticks={}{}",
                  m_index + 1, m_shift, at, m_steer.lost ? -1 : m_lastKillerId, m_steer.handedBack ? 1 : 0,
                  m_steer.taps, m_steer.ticks, m_steer.lost ? fmt::format(" stopped={}", m_steer.forced) : "");
        }
        bool const reordered = m_steer.reordered;
        this->clearSteer();
        m_shiftMode = ShiftMode::Retime;
        if (saved) {
            this->noteSteerSave();
            this->advanceSweep(true);
            return;
        }
        if (!reordered) {
            this->advanceSweep(false);
            return;
        }
        survived = false;
    } else if (m_shiftMode == ShiftMode::Retime && !m_recoveryActive && m_fine <= 1) {
        // The shift's own Retime leg: a steer leg plays what it played up to
        // react, and ends where it ended.
        m_steerRetimeDeath = survived ? UINT32_MAX : Bot::get()->updater().getFrame();
        m_steerRetimeTarget = m_testTarget;
        if (m_shift == 0 && m_phase == Phase::Nominal && !m_entryActive)
            m_steerNominalDiverged = m_pathDiverged;
    }
    // Once a side has a steer save, the next shifts try steering straight
    // after Retime. A shift's verdict is the OR of its legs, so the order
    // changes no window; it skips the Buffer and recovery legs a saved shift
    // would have run first (only bufferAssisted can differ, logged as
    // reordered).
    if (!wasSteer && !survived && !m_recoveryActive && m_shiftMode == ShiftMode::Retime && m_shift != 0 &&
        (m_phase == Phase::Earlier ? m_steerSavedNeg : m_phase == Phase::Later && m_steerSavedPos) &&
        this->beginSteerLeg(true))
        return;

    if (!survived && !m_recoveryActive && m_shiftMode == ShiftMode::Retime &&
        !m_bufferTried && m_shift != 0) {
        m_bufferTried = true;
        // GucciBot (2026-11-09): sub-tick legs too (beginShift); theirs runs
        // even across a neighbouring input, with the warning, as it did when
        // every sub-tick leg was Buffer.
        if (m_fine > 1 || this->bufferShiftValid(m_shift)) {
            this->beginShift(m_shift, ShiftMode::Buffer);
            return;
        }
    }

    // GucciBot (2026-10-23): not a recovery leg. One that rescued a shift whose
    // Buffer try had died still had that try's mode, so it came in here: it was
    // counted as buffer-assisted, and it returned before m_recoveryActive was
    // cleared below, so the next shift skipped its own Buffer try and went on
    // from this one's recovery offset.
    if (survived && m_shiftMode == ShiftMode::Buffer && !m_recoveryActive) {
        m_bufferSurvivors++;
        this->advanceSweep(true);
        return;
    }

    if (m_algo == Algorithm::RecoveryRange && !m_recoveryActive &&
        m_fine <= 1) {
        if (survived) {
            this->advanceSweep(true);
            return;
        }
        m_recoveryOffset = -m_recovery;
        this->beginRecovery();
        return;
    }

    if (m_recoveryActive) {
        m_recoveryActive = false;
        if (survived) {
            this->advanceSweep(true);
            return;
        }
        m_recoveryOffset++;
        if (m_recoveryOffset > m_recovery) {
            this->deadShift();  // GucciBot (2026-11-10): Ship Steering's last try
            return;
        }
        this->beginRecovery();
        return;
    }

    if (!survived) {
        this->deadShift();  // GucciBot (2026-11-10): Ship Steering's last try
        return;
    }
    this->advanceSweep(survived);
}

void FrameWindowAnalyzer::advanceSweep(bool survived) {
    this->keepHit(survived);  // GucciBot (2026-12-27): visual difficulty
    // GucciBot (2026-10-23): a check of Faster sub-tick search's bracket goes
    // to its own steps, and is never a hole in the window. (Only ever set with
    // the switch on.)
    if (m_seedLeg) {
        this->advanceSeed(survived);
        return;
    }

    if (!survived && !m_recoveryActive &&
        m_deadShifts.size() < MAX_DEAD_TRACKED)
        m_deadShifts.push_back(m_shift);

    bool counting = true;
    if (m_phase == Phase::Earlier)
        counting = m_negCounting;
    else if (m_phase == Phase::Later)
        counting = m_posCounting;

    if (m_nominalDied) counting = true;

    if (survived && counting && !m_bisect) {
        m_validCount++;
        // GucciBot (2026-11-10): a count past the side's first steer save,
        // which the plain band leaves out.
        if (!m_entryActive && m_fine <= 1 && ((m_phase == Phase::Earlier && m_steerSavedNeg) ||
                               (m_phase == Phase::Later && m_steerSavedPos)))
            m_steerCounted++;
    }

    // GucciBot (2026-10-23): Max Window, from anticroom's antics-counter beta.6
    // changelog. A whole-frame count that reaches it stops here: the input is
    // marked wide (N+) and the run moves on, instead of sweeping out to the
    // Search distance. Only the plain count, where m_validCount is the
    // unbroken run around the macro's own timing - not an entry-sweep re-test,
    // and not the search for any survivor once the nominal has died.
    // GucciBot (2026-11-10): by the plain count (Ship Steering aside), so
    // steering never marks an input wide: a wide mark loses its sub-tick pass
    // and the next input its entry band. A steered count past Max Window is
    // reported as counted, not as N+.
    if (survived && counting && m_fine <= 1 && m_maxWin > 0 &&
        this->plainValid() >= m_maxWin && !m_nominalDied && !m_entryActive) {
        if (m_phase == Phase::Earlier)
            m_low = m_shift;
        else if (m_phase == Phase::Later)
            m_high = m_shift;
        m_hitMaxWindow = true;
        FWLOG("[fw][click {}] window reached Max Window ({}) at shift {:+d}, "
              "marked wide",
              m_index + 1, m_maxWin, m_shift);
        this->finishClick();
        return;
    }

    if (m_nominalDied && survived && m_phase != Phase::Nominal) {
        if (m_validCount == 1) {
            m_low = m_shift;
            m_high = m_shift;
        } else {
            m_low = std::min(m_low, m_shift);
            m_high = std::max(m_high, m_shift);
        }
        FWLOG(
            "[fw][click {}] survivable alignment at shift {:+d} (fine={}x)",
            m_index + 1, m_shift, m_fine);
    }

    if (!survived) {
        if (m_phase == Phase::Earlier)
            m_negCounting = false;
        else if (m_phase == Phase::Later)
            m_posCounting = false;
    }

    if (m_phase == Phase::Nominal) {
        if (!survived) {
            m_nominalDied = true;
            m_forceFullSweep = this->captureDiedInSpan();
            if (m_entryActive) {
                FWLOG(
                    "[fw][click {}] entry {:+d}: macro dies here (frame {})",
                    m_index + 1, m_entryOffset,
                    Bot::get()->updater().getFrame());
            } else if (m_pathDiverged) {
                if (m_fine == 1) {
                    m_desynced++;
                    m_desyncPending = true;
                }
                FWWARN(
                    "[fw][click {}] RESTORE MISMATCH @ frame {}: left the "
                    "captured path before dying at {}, checkpoint did not "
                    "reproduce the capture",
                    m_index + 1, m_recorded,
                    Bot::get()->updater().getFrame());
            } else {
                if (m_fine == 1) {
                    m_desynced++;
                    m_desyncPending = true;
                }
                FWWARN(
                    "[fw][click {}] DESYNC @ frame {}: nominal died at {}, "
                    "killer id {} at ({:.1f},{:.1f}), path matched up to the "
                    "death",
                    m_index + 1, m_recorded,
                    Bot::get()->updater().getFrame(), m_lastKillerId,
                    m_lastKillerPos.x, m_lastKillerPos.y);
            }
        } else {
            m_low = 0;
            m_high = 0;
        }

        if (!survived && !m_entryActive && !m_forceFullSweep) {
            m_low = 0;
            m_high = 0;
            m_validCount = 0;
            FWLOG(
                "[fw][click {}] sweep skipped: nominal does not reproduce, "
                "{} offsets unprobed",
                m_index + 1, m_maxNeg + m_maxPos);
            this->finishClick();
            return;
        }

        if (m_bisect && !m_scanning && (!survived || m_forceFullSweep)) {
            m_bisect = false;
            FWLOG(
                "[fw][click {}] bisect off ({}), using the linear sweep",
                m_index + 1,
                survived ? "capture died in this span" : "nominal died");
        }

        if (m_scanning) {
            if (survived) {
                m_scanning = false;
            } else {
                m_phase = Phase::Earlier;
                m_scanLastDead = -m_maxNeg - 1;
                this->beginShift(-m_maxNeg);
                return;
            }
        }

        if (m_bisect) {
            // GucciBot (2026-10-23): Faster sub-tick search starts each side
            // from the whole-frame edge where it can (never with it off).
            if (m_seedPlan && (m_maxNeg > 0 || m_maxPos > 0)) {
                this->seedSubtickSide(m_maxNeg > 0 ? Phase::Earlier
                                                   : Phase::Later);
                return;
            }
            m_gallopping = true;
            m_gallopStep = m_scanStep;
            if (m_maxNeg > 0) {
                m_phase = Phase::Earlier;
                m_bisectLo = -m_maxNeg;
                m_bisectHi = 0;
                this->beginShift(this->nextBisectShift());
                return;
            }
            if (m_maxPos > 0) {
                m_phase = Phase::Later;
                m_bisectLo = 0;
                m_bisectHi = m_maxPos;
                this->beginShift(this->nextBisectShift());
                return;
            }
            m_validCount = 1;
            this->finishClick();
            return;
        }

        if (m_maxNeg > 0) {
            m_phase = Phase::Earlier;
            m_shift = -1;
        } else if (m_maxPos > 0) {
            m_phase = Phase::Later;
            m_shift = 1;
        } else {
            this->finishClick();
            return;
        }
        this->beginShift(m_shift);
        return;
    }

    if (m_scanning) {
        if (!survived) m_scanLastDead = m_shift;

        if (survived) {
            m_scanning = false;
            m_islandSeed = m_shift;
            m_low = m_shift;
            m_high = m_shift;
            FWLOG(
                "[fw][click {}] island scan: survivor at shift {:+d} after "
                "{} legs, bisecting edges",
                m_index + 1, m_shift, m_legCounter);

            m_gallopping = true;
            m_gallopStep = m_scanStep;
            int64_t const floor =
                std::max<int64_t>(-m_maxNeg, m_scanLastDead + 1);
            if (m_shift > floor) {
                m_phase = Phase::Earlier;
                m_bisectLo = floor;
                m_bisectHi = m_shift;
                this->beginShift(this->nextBisectShift());
                return;
            }
            m_phase = Phase::Later;
            m_bisectLo = m_shift;
            m_bisectHi = m_maxPos;
            if (m_bisectLo < m_bisectHi) {
                this->beginShift(this->nextBisectShift());
                return;
            }
            m_validCount = 1;
            this->finishClick();
            return;
        }

        int64_t next = m_shift + m_scanStep;
        if (next == 0) next = m_scanStep;
        if (next <= m_maxPos) {
            this->beginShift(next);
            return;
        }

        m_low = 0;
        m_high = 0;
        m_validCount = 0;
        FWLOG(
            "[fw][click {}] island scan: nothing survives anywhere in "
            "-{}..+{} fine ticks ({} legs)",
            m_index + 1, m_maxNeg, m_maxPos, m_legCounter);
        this->finishClick();
        return;
    }

    if (m_phase == Phase::Earlier && m_bisect) {
        if (survived) {
            m_bisectHi = m_shift;
        } else {
            m_bisectLo = m_shift + 1;
            m_gallopping = false;
        }

        if (m_bisectLo < m_bisectHi) {
            this->beginShift(this->nextBisectShift());
            return;
        }

        m_low = m_bisectLo;
        FWLOG("[fw][click {}] search: earliest surviving shift {:+d}",
              m_index + 1, m_low);

        if (m_maxPos <= 0) {
            m_validCount = m_high - m_low + 1;
            this->finishClick();
            return;
        }

        // GucciBot (2026-10-23): Faster sub-tick search, the later side.
        if (m_seedPlan) {
            this->seedSubtickSide(Phase::Later);
            return;
        }

        m_phase = Phase::Later;
        m_gallopping = true;
        m_gallopStep = m_scanStep;
        m_bisectLo = m_islandSeed;
        m_bisectHi = m_maxPos;
        if (m_bisectLo >= m_bisectHi) {
            m_high = m_bisectLo;
            m_validCount = m_high - m_low + 1;
            this->finishClick();
            return;
        }
        this->beginShift(this->nextBisectShift());
        return;
    }

    if (m_phase == Phase::Later && m_bisect) {
        if (survived) {
            m_bisectLo = m_shift;
        } else {
            m_bisectHi = m_shift - 1;
            m_gallopping = false;
        }

        if (m_bisectLo < m_bisectHi) {
            this->beginShift(this->nextBisectShift());
            return;
        }

        m_high = m_bisectLo;
        m_validCount = m_high - m_low + 1;
        FWLOG(
            "[fw][click {}] search: latest surviving shift {:+d}, window "
            "{}..{} = {} fine ticks in {} legs",
            m_index + 1, m_high, m_low, m_high, m_validCount, m_legCounter);
        this->finishClick();
        return;
    }

    if (m_phase == Phase::Earlier) {
        if (survived && m_negCounting) m_low = m_shift;
        this->noteSweepStep(survived, m_negCounting);

        bool const keepGoing = m_fullRangeSweep->inner() || survived ||
                               m_forceFullSweep ||
                               m_deadRun <= DEAD_RUN_MARGIN;
        if (keepGoing && m_shift - 1 >= -m_maxNeg) {
            this->beginShift(m_shift - 1);
            return;
        }

        if (m_maxPos <= 0) {
            this->finishClick();
            return;
        }
        m_phase = Phase::Later;
        m_deadRun = 0;
        this->beginShift(1);
        return;
    }

    if (survived && m_posCounting) m_high = m_shift;
    this->noteSweepStep(survived, m_posCounting);

    bool const keepGoing = m_fullRangeSweep->inner() || survived ||
                           m_forceFullSweep || m_deadRun <= DEAD_RUN_MARGIN;
    if (keepGoing && m_shift + 1 <= m_maxPos) {
        this->beginShift(m_shift + 1);
        return;
    }

    this->finishClick();
}

// GucciBot (2026-11-10): Ship Steering, built from Antic's Counter's behavior
// (anticroom's; its UI, results and log lines only, no source). A steer leg is
// one more test of a ship shift that died every other way: the shifted click
// (the input and its own release) plays as Retime places it, the rest of the
// recording waits, and from `react` the controller (steer.hpp) taps the button
// to fly back onto the capture's line. Once it is back on it (the handback)
// the recording's own inputs play again on their recorded frames. It never
// changes a shift that already lives, so no window gets narrower, and the taps
// go to GD's input queue only (processQueuedButtons): nothing is recorded.
//
// 2026-11-16, beta.17's rule (Nigel: "whatever anti does"), read off its
// [fw][steer][arm]/[handback]/[saved] lines on KOCMOC:
// - The reaction clock starts where the run leaves the recorded line: the
//   click's last shifted action (a press's release, else the input itself),
//   so react = the frame after it + the reaction time. Before, it started at the
//   input's recorded frame (beta.16's), which let a late shift steer before
//   its own release had played and an early one steer straight away.
// - The steering hands back by the plain leg's end (`end`, the tick after
//   it) at the latest, on the line or not, and the shift counts only if the
//   player then lives on the recorded inputs to the next click's own leg end
//   (`target`). Before, alive at the plain leg's end was enough, handed back
//   or not; real play found 11 of 27 such KOCMOC saves die soon after it.
// - No room (no whole tap fits between react and `end`, or the recorded line
//   leaves this stretch of ship first): the shift counts the plain way.
void FrameWindowAnalyzer::clearSteer() { m_steer = Steer{}; }

bool FrameWindowAnalyzer::inSteerClick(size_t k, size_t ai, size_t rel) const {
    if (k == ai || this->inClickTick(k, ai)) return true;
    return rel != NO_INDEX && (k == rel || this->inClickTick(k, rel));
}

void FrameWindowAnalyzer::deadShift() {
    if (this->beginSteerLeg(false)) return;
    this->advanceSweep(false);
}

void FrameWindowAnalyzer::noteSteerSave() {
    m_steerSaves++;
    if (m_phase == Phase::Earlier && !m_steerSavedNeg) {
        m_steerSavedNeg = true;
        m_plainLow = m_low;
    } else if (m_phase == Phase::Later && !m_steerSavedPos) {
        m_steerSavedPos = true;
        m_plainHigh = m_high;
    }
}

bool FrameWindowAnalyzer::beginSteerLeg(bool reordered) {
    if (!m_steerOn || m_steerTried) return false;
    if (m_fine != 1 || m_entryActive || m_seedLeg || m_bisect || m_scanning || m_recoveryActive) return false;
    if (m_phase != Phase::Earlier && m_phase != Phase::Later) return false;
    if (m_shift == 0 || m_nominalDied) return false;
    if (!(m_phase == Phase::Earlier ? m_negCounting : m_posCounting)) return false;
    if (m_index >= m_samples.size()) return false;
    auto const& s = m_samples[m_index];
    if (s.gamemode != 'H') return false;
    if (m_steerRetimeDeath == UINT32_MAX) return false;
    m_steerTried = true;

    auto* pl = PlayLayer::get();
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    int64_t const recorded = static_cast<int64_t>(m_recorded);
    int64_t const first = std::min(recorded, recorded + m_shift);

    // GucciBot (2026-11-16): beta.17's frames (see above), off the recorded
    // frames, so every shift of one click gets the same end and target. The
    // click's last action, the next input after the click (its start ends the
    // plain leg) and the one after that (it ends the next click's leg), by
    // legReach's rules: Slack frames before them.
    size_t const ai = s.actionIndex;
    size_t const rel = this->pairedReleaseFor(ai);
    int64_t const clickLast =
        rel != NO_INDEX && rel < m_originalFrames.size() ? static_cast<int64_t>(m_originalFrames[rel]) : recorded;
    auto const inputAfter = [&](size_t after, size_t lead) {
        for (size_t k = after + 1; k < actions.size(); k++)
            if (isMeasurableInput(actions[k]) && this->movesWith(k, s.player2) && !this->inSteerClick(k, ai, rel) &&
                !this->inClickTick(k, lead))
                return k;
        return NO_INDEX;
    };
    size_t const next = inputAfter(rel != NO_INDEX ? std::max(ai, rel) : ai, ai);
    size_t const beyond = next != NO_INDEX ? inputAfter(next, next) : NO_INDEX;
    int64_t const horizon = static_cast<int64_t>(m_horizon);
    int64_t plainEnd = clickLast + horizon - 1;
    int64_t legTarget = plainEnd;
    if (next != NO_INDEX) {
        int64_t const nf = static_cast<int64_t>(m_originalFrames[next]);
        plainEnd = clickLast + std::clamp<int64_t>(std::max<int64_t>(nf - clickLast - m_slack_, 0),
                                                   MIN_HORIZON, horizon) - 1;
        // No MIN_HORIZON here: the counter's target for a 6-frame next click
        // (KOCMOC 6630/6636) is 6633, Slack + 1 before its release.
        legTarget = beyond != NO_INDEX
                        ? std::min(static_cast<int64_t>(m_originalFrames[beyond]) - m_slack_ - 1, nf + horizon - 1)
                        : nf + horizon - 1;
    }
    int64_t endAt = plainEnd + 1;
    // GucciBot (2026-11-16, review): the handback has to come before the
    // next recorded input. The gate holds that input back until the handback
    // (steerSwallows), and the tick decided at nf - 1 looks it up (one frame
    // ahead), so a handback at nf or later would drop the next click. That
    // happens with Slack 0 (end = nf) or in the MIN_HORIZON clamp (end =
    // clickLast + 12 with nf at or before it). The room check below then
    // skips the shift as "short" when no tap fits.
    if (next != NO_INDEX) endAt = std::min<int64_t>(endAt, static_cast<int64_t>(m_originalFrames[next]) - 1);
    uint32_t const end = static_cast<uint32_t>(std::max<int64_t>(0, endAt));
    // With Check Past Next Input on, the shift's own Retime leg played on
    // past the next click (legReach); a steered save must live at least as
    // far as that, never a shorter test than a plain shift. I'm not sure this
    // is exactly beta.17's target with that setting (step S1 didn't run it),
    // but it can only make the steered test longer.
    if (m_pastNext) legTarget = std::max<int64_t>(legTarget, static_cast<int64_t>(m_steerRetimeTarget));
    uint32_t const target = static_cast<uint32_t>(std::max<int64_t>(end, legTarget));
    auto const skip = [&](char const* why, long& counter, std::string const& more = {}) {
        counter++;
        FWLOG("[fw][steer][{}] click {} rec={} shift={:+d}{}", why, m_index + 1, m_recorded, m_shift, more);
        return false;
    };
    if (!pl || pl->m_isPlatformer) return skip("platformer", m_steerTot.skipped);
    if (m_steerNominalDiverged) return skip("diverged", m_steerTot.skipped);
    // Paired dual clicks (pairDualClicks): the gate holds back both flags'
    // tails, but taps go to the measured flag only, so the partner's own
    // clicks would go missing until the handback.
    if (!m_partner.empty()) return skip("pairs", m_steerTot.skipped);

    // The TPS at the input; a TPS change inside the leg skips it, and the fit
    // stops at the TPS changes either side.
    double tps = m_baseTps;
    for (size_t k = 0; k < actions.size(); k++) {
        if (actions[k].m_type != slc::ActionType::TPS) continue;
        int64_t const f = m_originalFrames[k];
        if (f <= recorded) tps = actions[k].m_tps;
        if (f >= first && f <= static_cast<int64_t>(target))
            return skip("tps", m_steerTot.skipped, fmt::format(" tps change at {}", f));
    }
    int const reactT = gucci::steer::reactTicks(m_steerReactMs, tps);
    int const span = gucci::steer::ticksAt(gucci::steer::kFitSpan240, tps);
    int64_t fitLo = std::max<int64_t>(0, recorded - span);
    int64_t fitHi = recorded + span;
    for (size_t k = 0; k < actions.size(); k++) {
        if (actions[k].m_type != slc::ActionType::TPS) continue;
        int64_t const f = m_originalFrames[k];
        if (f <= recorded) fitLo = std::max(fitLo, f + 1);
        else fitHi = std::min(fitHi, f - 1);
    }
    // GucciBot (2026-11-16): the clock starts where the run leaves the
    // recorded line, the click's last shifted action (beta.17's start; it was
    // the input's recorded frame, beta.16's). A late shift's click has always
    // played by then, so no shift is too late to steer; one past the room
    // left before `end` is (beta.17's "noroom").
    // `start` is the first frame after the moved click, in GucciBot's labels:
    // the counter logs Silicate's, one lower for an input (CLAUDE.md section
    // 4), so its start and react read one lower than these. Its leg ends and
    // targets read the same as Calculate's (legReach, 2026-11-09). Real play
    // backs the extra frame: the counter's 6324r -5 save, rebuilt from its
    // log, dies at its log's tap frames and lives one frame later (step K1).
    // Room means one whole tap (a press held for the dwell) fits before
    // `end`: beta.17's "noroom" lines all have its react + 10 ticks at or
    // past its end, its arm lines all before (KOCMOC: 6209 -5 arms at its
    // react 6237, end 6248; 6218r +2 has no room at its react 6244).
    int64_t const start = clickLast + m_shift + 1;
    uint32_t const react = static_cast<uint32_t>(std::max<int64_t>(0, start + reactT));
    int const dwellT = gucci::steer::ticksAt(gucci::steer::kDwell240, tps);
    if (static_cast<int64_t>(react) + dwellT > static_cast<int64_t>(end))
        return skip("short", m_steerTot.shortLegs, fmt::format(" start={} react={} end={}", start, react, end));
    // The steer leg plays the Retime leg's inputs up to react, so it would
    // die where that did, unless Retime had moved a later input of the tail
    // before that (the steer leg holds those back).
    int64_t sameUntil = react;
    for (size_t k = ai; k < actions.size(); k++)
        if (this->inRetimeTail(k, ai, s.player2) && !this->inSteerClick(k, ai, rel))
            sameUntil = std::min<int64_t>(sameUntil, static_cast<int64_t>(m_originalFrames[k]) + m_shift);
    if (static_cast<int64_t>(m_steerRetimeDeath) < sameUntil)
        return skip("early", m_steerTot.early, fmt::format(" died={} react={}", m_steerRetimeDeath, react));
    for (uint32_t const d : m_captureDeaths)
        if (d >= m_branchFrame && d <= target)
            return skip("noclip", m_steerTot.skipped, fmt::format(" capture died at {}", d));
    for (size_t k = 0; k < actions.size(); k++) {
        int64_t const f = m_originalFrames[k];
        auto const type = actions[k].m_type;
        if ((type == slc::ActionType::Death || type == slc::ActionType::Restart ||
             type == slc::ActionType::RestartFull) &&
            f >= react && f <= target)
            return skip("practice", m_steerTot.skipped, fmt::format(" action at {}", f));
    }

    int const lineIdx = movesPlayer2(pl, s.player2) ? 1 : 0;
    int const look = gucci::steer::ticksAt(gucci::steer::kLook240, tps);
    auto const& line = m_line[lineIdx];
    if (line.size() <= static_cast<size_t>(target) + look || recorded >= static_cast<int64_t>(line.size()) ||
        !(line[recorded].flags & gucci::steer::kShip))
        return skip("noline", m_steerTot.skipped);
    bool const upside = line[recorded].flags & gucci::steer::kUpside;
    // GucciBot (2026-11-16): and before the recorded line leaves this stretch
    // of ship (a portal, a gravity or size change): beta.17's "limit" (6650
    // -6 has no room at react 6679, limit 6679, end 6758; 7260 +12..+14,
    // whose react comes after the ship portal, never arm).
    {
        uint8_t const keep = gucci::steer::kValid | gucci::steer::kShip;
        uint8_t const same = gucci::steer::kUpside | gucci::steer::kMini;
        int64_t limit = recorded;
        while (limit + 1 < static_cast<int64_t>(line.size()) && limit + 1 <= static_cast<int64_t>(target) &&
               (line[limit + 1].flags & keep) == keep &&
               (line[limit + 1].flags & same) == (line[recorded].flags & same))
            limit++;
        if (limit < static_cast<int64_t>(target) && static_cast<int64_t>(react) + dwellT > limit)
            return skip("short", m_steerTot.shortLegs,
                        fmt::format(" start={} react={} limit={} (the ship stretch ends)", start, react, limit));
    }
    auto model = gucci::steer::fit(line.data(), line.size(), static_cast<size_t>(fitLo),
                                   static_cast<size_t>(std::max(fitLo, fitHi)), upside);
    if (!model.ok) {
        // What the fit window holds, for the log.
        int valid = 0, ship = 0, alive = 0, ground = 0, flipped = 0, held = 0;
        for (int64_t f = fitLo; f <= fitHi && f < static_cast<int64_t>(line.size()); f++) {
            uint8_t const fl = line[f].flags;
            valid += (fl & gucci::steer::kValid) != 0;
            ship += (fl & gucci::steer::kShip) != 0;
            alive += (fl & gucci::steer::kAlive) != 0;
            ground += (fl & gucci::steer::kGround) != 0;
            flipped += static_cast<bool>(fl & gucci::steer::kUpside) != upside;
            held += (fl & gucci::steer::kHold) != 0;
        }
        return skip("nomodel", m_steerTot.nomodel,
                    fmt::format(" hold={} free={} fit={}..{} valid={} ship={} alive={} ground={} otherGravity={} "
                                "held={}",
                                model.samplesHold, model.samplesFree, fitLo, fitHi, valid, ship, alive, ground,
                                flipped, held));
    }

    this->clearSteer();
    m_steer.armed = true;
    m_steer.reordered = reordered;
    m_steer.react = react;
    m_steer.end = end;
    m_steer.target = target;
    m_steer.line = lineIdx;
    m_steer.flag = s.player2;
    m_steer.tps = tps;
    m_steer.reactTicks = reactT;
    m_steer.dwell = gucci::steer::ticksAt(gucci::steer::kDwell240, tps);
    m_steer.look = look;
    m_steer.model = std::move(model);
    m_steerTot.armed++;
    if (reordered) m_steerTot.reordered++;
    FWLOG("[fw][steer][arm] click {} rec={} shift={:+d} {} start={} react={} end={} target={} retimeEnd={} retimeDied={} "
          "p{} tps={:.0f} lift={:.3f} v={:.2f}..{:.2f} samples={}/{} fit={}..{}{}",
          m_index + 1, m_recorded, m_shift, s.release ? "release" : "press", start, react, end, target,
          m_steerRetimeTarget, m_steerRetimeDeath, lineIdx + 1,
          tps, m_steer.model.lift, m_steer.model.vMin, m_steer.model.vMax, m_steer.model.samplesHold,
          m_steer.model.samplesFree, fitLo, fitHi, reordered ? " reordered" : "");
    this->beginShift(m_shift, ShiftMode::Steer);
    return true;
}

void FrameWindowAnalyzer::steerDecide(PlayLayer* pl) {
    auto& st = m_steer;
    uint32_t const t = Bot::get()->updater().getFrame();
    auto* p = st.line ? pl->m_player2 : pl->m_player1;
    auto const& line = m_line[st.line];
    auto const stop = [&](char const* why) {
        st.lost = true;
        st.forced = why;
        FWLOG("[fw][steer][stop] click {} shift={:+d} frame={} {}", m_index + 1, m_shift, t, why);
    };
    if (!p || line.empty()) return stop("noplayer");

    // GucciBot (2026-11-16): the latest handback (beta.17's, at its end on
    // every [handback] line, taps or none): the recording's own inputs play
    // again from here, and the leg's target decides.
    if (t >= st.end) {
        st.handedBack = true;
        st.handback = t;
        st.pending = -1;
        m_steerTot.handbacks++;
        m_steerTot.forced++;
        FWLOG("[fw][steer][handback] click {} shift={:+d} frame={} y={:.2f} vy={:.3f} forced=end", m_index + 1,
              m_shift, t, p->getPositionY(), p->m_yVelocity);
        return;
    }

    auto const held = p->m_holdingButtons.find(1);
    gucci::steer::State s;
    s.y = p->getPositionY();
    s.vy = static_cast<float>(p->m_yVelocity);
    s.hold = held != p->m_holdingButtons.end() && held->second;
    s.upside = p->m_isUpsideDown;
    s.ground = p->m_isOnGround && p->m_yVelocity == 0.0;  // as recordLine reads it

    // The line at the same tick; if the player is off it in x, by x (then
    // never a handback: the recording's frames would be the wrong time).
    float const x = p->getPositionX();
    int64_t base = t;
    if (t >= line.size() || !(line[t].flags & gucci::steer::kValid) || std::fabs(x - line[t].x) > 0.5f) {
        int64_t const lo = std::max<int64_t>(0, static_cast<int64_t>(t) - 60);
        int64_t const hi = std::min<int64_t>(static_cast<int64_t>(line.size()) - 1, static_cast<int64_t>(t) + 60);
        int64_t best = -1;
        for (int64_t f = lo; f <= hi; f++)
            if ((line[f].flags & gucci::steer::kValid) && std::fabs(x - line[f].x) <= 0.5f &&
                (best < 0 || std::fabs(x - line[f].x) < std::fabs(x - line[best].x)))
                best = f;
        if (best < 0) return stop("x");
        if (!st.noHandback) FWLOG("[fw][steer][x] click {} frame={} line by x at {}", m_index + 1, t, best);
        st.noHandback = true;
        base = best;
    }
    auto const& at = line[static_cast<size_t>(base)];

    if (t >= st.react) {
        char const* forced = nullptr;
        if (!p->m_isShip) forced = "mode";
        else if ((p->m_vehicleSize != 1.f) != static_cast<bool>(at.flags & gucci::steer::kMini)) forced = "size";
        else if (s.upside != static_cast<bool>(at.flags & gucci::steer::kUpside)) forced = "gravity";
        if (forced && st.noHandback) return stop(forced);
        if (forced || (!st.noHandback && gucci::steer::onLine(st.model, s, at))) {
            st.handedBack = true;
            st.handback = t;
            st.pending = -1;
            m_steerTot.handbacks++;
            if (forced) m_steerTot.forced++;
            FWLOG("[fw][steer][handback] click {} shift={:+d} frame={} dy={:.2f} dvy={:.2f}{}", m_index + 1, m_shift,
                  t, s.y - at.y, s.vy - at.vy, forced ? fmt::format(" forced={}", forced) : std::string());
            return;
        }
    }

    st.ticks++;
    m_steerTot.ticks++;
    // The line from the tick the decision lands on, `look` points, held at
    // the leg's end (its target, past the handback, where the recording plays).
    std::vector<gucci::steer::LinePoint> ahead(static_cast<size_t>(st.look));
    int64_t const offset = base - static_cast<int64_t>(t);
    for (int k = 0; k < st.look; k++) {
        int64_t f = std::min<int64_t>(static_cast<int64_t>(t) + 1 + k, st.target) + offset;
        f = std::clamp<int64_t>(f, 0, static_cast<int64_t>(line.size()) - 1);
        ahead[static_cast<size_t>(k)] = line[static_cast<size_t>(f)];
    }
    int const since = static_cast<int>(static_cast<int64_t>(t) + 1 - static_cast<int64_t>(st.lastChange));
    float e = 0.f;
    auto const d = gucci::steer::decide(st.model, s, since, st.dwell, st.look, ahead.data(), at, &e);
    if (d == gucci::steer::Decision::Keep) return;
    st.pending = d == gucci::steer::Decision::Press ? 1 : 0;
    st.pendingAt = t;
    st.lastChange = t + 1;
    st.taps++;
    m_steerTot.taps++;
    FWLOG("[fw][steer][tap] click {} shift={:+d} frame={} {} y={:.2f} line={:.2f} vy={:.3f} e={:.2f}", m_index + 1,
          m_shift, t + 1, st.pending ? "press" : "release", s.y, at.y, s.vy, e);
}

bool FrameWindowAnalyzer::steerSwallows(size_t k) const {
    if (!m_running || !m_steer.armed || k >= m_steer.gate.size() || !m_steer.gate[k]) return false;
    if (m_steer.lost || !m_steer.handedBack) return true;
    return k < m_originalFrames.size() && m_originalFrames[k] <= m_steer.handback;
}

std::optional<bool> FrameWindowAnalyzer::takeSteerTap(bool recordedSameTick) {
    if (!this->steering() || m_steer.pending < 0) return std::nullopt;
    bool const hold = m_steer.pending == 1;
    m_steer.pending = -1;
    uint32_t const now = Bot::get()->updater().getFrame();
    if (now != m_steer.pendingAt || recordedSameTick) {
        FWWARN("[fw][steer] click {}: tap for frame {} dropped ({})", m_index + 1, m_steer.pendingAt + 1,
               recordedSameTick ? "a recorded input of that player on the same tick" : "a different tick");
        m_steer.lost = true;
        m_steer.forced = "tap";
        return std::nullopt;
    }
    return hold;
}

void FrameWindowAnalyzer::noteSweepStep(bool survived, bool counting) {
    if (!survived) {
        m_deadRun++;
        return;
    }

    m_deadRun = 0;
    if (counting || m_splitWindow) return;

    m_splitWindow = true;
    m_splitShift = m_shift;
    FWWARN(
        "[fw][click {}] shift {:+d} survives past a gap, reported window is "
        "macro-relative",
        m_index + 1, m_shift);
}

int64_t FrameWindowAnalyzer::nextBisectShift() const {
    if (m_phase == Phase::Earlier) {
        if (m_gallopping)
            return std::max(m_bisectLo, m_bisectHi - m_gallopStep);
        return m_bisectLo + (m_bisectHi - m_bisectLo) / 2;
    }
    if (m_gallopping)
        return std::min(m_bisectHi, m_bisectLo + m_gallopStep);
    return m_bisectLo + (m_bisectHi - m_bisectLo + 1) / 2;
}

void FrameWindowAnalyzer::noteCaptureDeath(uint32_t frame) {
    if (!m_captureDeaths.empty() && m_captureDeaths.back() == frame) return;
    if (m_captureDeaths.size() >= MAX_CAPTURE_DEATHS) return;

    m_captureDeaths.push_back(frame);
    if (m_captureDeaths.size() > 1)
        FWWARN(
            "[fw][capture] died again at frame {} ({} total), still on "
            "noclip",
            frame, m_captureDeaths.size());
}

uint32_t FrameWindowAnalyzer::captureDeathInSpan() const {
    if (!m_captureNoclip || m_captureDeaths.empty()) return UINT32_MAX;

    uint32_t const lo = m_branchFrame;
    uint32_t hi = m_index + 1 < m_samples.size()
                      ? m_samples[m_index + 1].frame
                      : m_recorded + m_horizon;
    // GucciBot (2026-10-23): with Check Past Next Input the nominal leg runs
    // on past the next input, so a capture death up to its end is in this
    // click's span too. Otherwise the nominal leg dies there, the click reads
    // as desynced, and its full sweep never runs. The same with the 2-player
    // fixes in a 2-player level, where it runs on past the other player's
    // inputs to this player's next one (legReach).
    if (m_pastNext || this->countsByPlayer())
        hi = std::max(hi, m_nominalTarget);

    for (uint32_t const d : m_captureDeaths)
        if (d >= lo && d <= hi) return d;
    return UINT32_MAX;
}

bool FrameWindowAnalyzer::captureDiedInSpan() const {
    return this->captureDeathInSpan() != UINT32_MAX;
}

// ---- GucciBot (2026-10-23): Faster sub-tick search --------------------------
//
// From anticroom's antics-counter beta.6 changelog ("Small CBF count speed
// optimization"). We have the changelog, not the code, so the search is ours.
//
// A sub-tick (CBF) pass searches each side out from the input's own timing in
// steps of Search stride (5% of a tick), then bisects the step where a test
// first dies: 70 to 80 tests an input in Nigel's log, for edges the
// whole-frame pass had already found to the tick. With the switch on, a side
// starts from there. The whole-frame pass kept the edge tick and lost the tick
// past it, so the edge lies between the two: the side tests each whole tick
// out to the edge tick (they should survive), then the tick past it (it should
// die), and bisects the tick between, as the usual search bisects its last
// step. About 9 tests a side, and the same edge wherever the window has no gap.
//
// Where the window has a gap narrower than a tick, the two searches can end in
// different places. This one tests whole ticks and then bisects, so it can
// step over the gap and report the window wider than the usual search, which
// stops at the first test that dies. Less often it reports it narrower: its
// bisect can land on a dead slot that the usual search's stride stepped over.
// Of two runs that disagree on a side, the one that tested a slot that died
// inside the other's window has the strict edge on that side.
//
// The checks are there because the two passes don't test a shift the same
// way. A sub-tick test moves the input alone (Buffer). The whole-frame pass
// first moved the player's later inputs with it (Retime), and with Recovery
// Range it can rescue a shift by moving the next input. When a check disagrees
// with the whole-frame count, that side is searched the usual way after all,
// from the start, so it ends as it would with the switch off; the checks never
// count as holes in the window. A side whose edge sits on the search limit, or
// whose tick past the edge is out of reach, is searched the usual way too.

// Nothing left of a seeded plan: for a new input, an entry pass and each plan.
void FrameWindowAnalyzer::clearSubtickSeed() {
    m_seedPlan = false;
    m_seedStarted = false;
    m_seedLeg = false;
    m_seedOuterStep = false;
    m_fineNominalSkipped = false;
    m_seedInner = 0;
    m_seedOuter = 0;
    m_seedEarly = SeedMode::Off;
    m_seedLate = SeedMode::Off;
    m_seedWhy = "";
    m_seedEarlyWhy = "";
    m_seedLateWhy = "";
}

// Whether this input's sub-tick pass is seeded, side by side. Everything off
// with the switch off.
void FrameWindowAnalyzer::planSubtickSeed(bool coarseHoles) {
    this->clearSubtickSeed();
    if (!m_fastSub) return;

    // The whole window, as the whole-frame pass left it.
    if (!m_bisect)
        m_seedWhy = "Bisect edges is off, or Full range sweep is on";
    else if (m_scanning || m_coarseNominalDied)
        m_seedWhy = "the macro's own timing dies here";
    else if (coarseHoles ||
             m_coarseHigh - m_coarseLow + 1 != m_coarseWindow)
        m_seedWhy = "the whole-frame window has a gap";
    else if (m_splitWindow)
        m_seedWhy = "a shift past a gap in the whole-frame window survives";
    if (*m_seedWhy) {
        FWLOG("[fw][click {}] faster sub-tick search: not here, {}",
              m_index + 1, m_seedWhy);
        return;
    }

    // Each side: the edge tick and the tick past it, both tested by the
    // whole-frame pass and inside this pass's range. `edge` is in ticks out
    // from the input, `coarseRoom` the whole-frame pass's range that side.
    auto const side = [this](int64_t edge, int64_t coarseRoom, int64_t room,
                             char const*& why) {
        if (room <= 0) return SeedMode::None;
        if (edge >= coarseRoom) {
            why = "its whole-frame edge is on the search limit";
            return SeedMode::Walk;
        }
        if ((edge + 1) * m_fine > room) {
            why = "the tick past its edge is out of reach";
            return SeedMode::Walk;
        }
        return SeedMode::Seeded;
    };
    m_seedEarly = side(-m_coarseLow, m_coarseMaxNeg, m_maxNeg, m_seedEarlyWhy);
    m_seedLate = side(m_coarseHigh, m_coarseMaxPos, m_maxPos, m_seedLateWhy);
    m_seedPlan = m_seedEarly == SeedMode::Seeded ||
                 m_seedLate == SeedMode::Seeded;
    if (!m_seedPlan) {
        m_seedWhy = "neither edge can be bracketed";
        FWLOG("[fw][click {}] faster sub-tick search: not here, {}",
              m_index + 1, m_seedWhy);
        return;
    }

    // The pass's own nominal test (slot 0) is left out only where it can do
    // nothing but repeat the whole-frame nominal, which survived. In a macro
    // with no sub-tick offsets, a slot-0 test puts every action, the input's
    // release too, on the frame the whole-frame nominal put it, arms no split
    // tick, runs to the same target from the same checkpoint and is stepped
    // and judged the same way, and Time-Based judged that nominal on that one
    // test. Not with Recovery Range, where the whole-frame nominal can have
    // survived only with the next input moved; and not in a macro recorded
    // with sub-tick offsets, where placing the input works its offset out
    // again in floating point (placeSubtick), which can come out a hair
    // different.
    m_fineNominalSkipped =
        !m_subtickMacro && m_algo == Algorithm::TimeBased;

    auto const plan = [this](SeedMode mode, int64_t edge, int64_t out,
                             char const* name, char const* why) {
        switch (mode) {
            case SeedMode::Seeded: {
                int64_t const a = edge * m_fine;
                int64_t const b = (edge + out) * m_fine;
                return fmt::format("{} edge in slots {:+d}..{:+d}", name,
                                   std::min(a, b - out), std::max(a, b - out));
            }
            case SeedMode::Walk:
                return fmt::format("{} side the usual way ({})", name, why);
            default:
                return fmt::format("no {} side", name);
        }
    };
    FWLOG("[fw][click {}] faster sub-tick search: {}, {}{}", m_index + 1,
          plan(m_seedEarly, m_coarseLow, -1, "earlier", m_seedEarlyWhy),
          plan(m_seedLate, m_coarseHigh, 1, "later", m_seedLateWhy),
          m_fineNominalSkipped
              ? "; slot 0 not tested again, the whole-frame nominal survived"
              : "");
}

// Starts one side of a seeded pass: from its bracket when it has one, the
// usual way when it hasn't.
void FrameWindowAnalyzer::seedSubtickSide(Phase side) {
    m_seedStarted = true;
    m_phase = side;
    bool const early = side == Phase::Earlier;
    if ((early ? m_seedEarly : m_seedLate) != SeedMode::Seeded) {
        this->walkSubtickSide(side);
        return;
    }
    int64_t const edge = early ? m_coarseLow : m_coarseHigh;
    int64_t const out = early ? -1 : 1;
    m_seedInner = edge * m_fine;
    m_seedOuter = (edge + out) * m_fine;
    // The first whole tick out from the input; when the edge is the input's
    // own tick (slot 0, the nominal), straight to the tick past it.
    if (edge == 0)
        this->launchSeedLeg(m_seedOuter, true);
    else
        this->launchSeedLeg(out * m_fine, false);
}

// One side the usual way, out from the input, set up exactly as advanceSweep
// sets it up with the switch off.
void FrameWindowAnalyzer::walkSubtickSide(Phase side) {
    m_phase = side;
    m_gallopping = true;
    m_gallopStep = m_scanStep;
    if (side == Phase::Earlier) {
        m_bisectLo = -m_maxNeg;
        m_bisectHi = 0;
    } else {
        m_bisectLo = m_islandSeed;
        m_bisectHi = m_maxPos;
        if (m_bisectLo >= m_bisectHi) {
            m_high = m_bisectLo;
            m_validCount = m_high - m_low + 1;
            this->finishClick();
            return;
        }
    }
    this->beginShift(this->nextBisectShift());
}

void FrameWindowAnalyzer::launchSeedLeg(int64_t slot, bool outer) {
    m_seedLeg = true;
    m_seedOuterStep = outer;
    this->beginShift(slot);
}

// A check came back (advanceSweep sends it here). A whole tick out to the edge
// tick should survive and the tick past the edge should die; then the tick
// between is bisected by advanceSweep's own bisect, without the gallop.
void FrameWindowAnalyzer::advanceSeed(bool survived) {
    m_seedLeg = false;
    bool const early = m_phase == Phase::Earlier;

    if (m_seedOuterStep == survived) {
        (early ? m_seedEarly : m_seedLate) = SeedMode::Fallback;
        FWLOG(
            "[fw][click {}] faster sub-tick search: tick {:+d} {} with the "
            "input moved alone, though the whole-frame count {} it; the {} "
            "side is searched the usual way",
            m_index + 1, m_shift / m_fine, survived ? "survives" : "dies",
            survived ? "found it dead" : "kept", early ? "earlier" : "later");
        this->walkSubtickSide(m_phase);
        return;
    }

    if (!m_seedOuterStep) {
        if (m_shift != m_seedInner)
            this->launchSeedLeg(m_shift + (early ? -m_fine : m_fine), false);
        else
            this->launchSeedLeg(m_seedOuter, true);
        return;
    }

    m_gallopping = false;
    if (early) {
        m_bisectLo = m_seedOuter + 1;
        m_bisectHi = m_seedInner;
    } else {
        m_bisectLo = m_seedInner;
        m_bisectHi = m_seedOuter - 1;
    }
    this->beginShift(this->nextBisectShift());
}

// How this input's sub-tick pass searched, for its "sub-tick search" line.
std::string FrameWindowAnalyzer::describeSubtickSearch() const {
    if (!m_fastSub) return "old walk";
    if (!m_seedPlan) return fmt::format("old walk (not seeded: {})", m_seedWhy);
    if (!m_seedStarted) return "old walk (its slot 0 test died)";
    auto const name = [](SeedMode mode, char const* why) {
        switch (mode) {
            case SeedMode::Seeded:
                return std::string("seeded");
            case SeedMode::Fallback:
                return std::string("fell back to the walk");
            case SeedMode::Walk:
                return fmt::format("walked, {}", why);
            default:
                return std::string("no room");
        }
    };
    bool const fellBack = m_seedEarly == SeedMode::Fallback ||
                          m_seedLate == SeedMode::Fallback;
    return fmt::format("{} (earlier side {}, later side {}{})",
                       fellBack ? "fallback" : "seeded",
                       name(m_seedEarly, m_seedEarlyWhy),
                       name(m_seedLate, m_seedLateWhy),
                       m_fineNominalSkipped ? ", slot 0 from the whole-frame "
                                              "nominal"
                                            : "");
}

bool FrameWindowAnalyzer::startSubframeProbe() {
    if (!m_subframeProbe->inner()) return false;
    if (m_fine > 1) return false;
    // GucciBot (2026-10-23): a window that reached Max Window is a lenient
    // one; no sub-tick pass, even with Count every input on.
    if (m_hitMaxWindow) return false;

    double const hz =
        static_cast<double>(std::clamp<int64_t>(m_cbfInputHz->inner(), 240,
                                               MAX_CBF_HZ));
    int64_t mult = std::clamp<int64_t>(
        std::llround(hz / std::max(1.0, m_baseTps)), 1, MAX_CBF_SLOTS);

    if (mult > MAX_RESOLVABLE_SLOTS) {
        if (!m_warnedResolution) {
            FWWARN(
                "[fw] {:.0f} Hz is {} slots/tick, past float resolution, "
                "clamping to {} ({:.0f} Hz)",
                hz, mult, MAX_RESOLVABLE_SLOTS,
                static_cast<double>(MAX_RESOLVABLE_SLOTS) * m_baseTps);
            m_warnedResolution = true;
        }
        mult = MAX_RESOLVABLE_SLOTS;
    }

    if (mult < 2) {
        FWLOG(
            "[fw][click {}] CBF skipped: {:.0f} Hz is under one slot at "
            "{:.0f} TPS",
            m_index + 1, hz, m_baseTps);
        return false;
    }

    int const tight = std::max(0, m_tightThreshold->inner());
    bool const impossible = m_nominalDied && this->captureDiedInSpan();
    if (m_nominalDied && !impossible) return false;
    // GucciBot (2026-11-10): by the plain band (Ship Steering aside), so
    // steering never changes which inputs get the sub-tick pass or where it
    // starts. The steered whole-frame mark is kept, and finishClick reports
    // the wider of the two.
    if (!impossible && !m_subframeAll->inner() && this->plainValid() > tight)
        return false;
    if (m_maxNeg <= 0 && m_maxPos <= 0) {
        FWLOG(
            "[fw][click {}] CBF skipped: no room either side",
            m_index + 1);
        return false;
    }

    m_haveSteeredMark = false;
    if (m_steerSaves > 0) {
        m_steeredMark = this->buildMark();
        m_steeredMark.steered = true;
        m_steeredMark.steerSaved = m_steerSaves;
        m_steeredMark.havePlain = true;
        m_steeredMark.plainLow = this->plainLow();
        m_steeredMark.plainHigh = this->plainHigh();
        m_haveSteeredMark = true;
    }
    m_coarseWindow = this->plainValid();
    m_coarseLow = this->plainLow();
    m_coarseHigh = this->plainHigh();
    m_coarseNominalDied = m_nominalDied;
    m_coarseMaxNeg = m_maxNeg;
    m_coarseMaxPos = m_maxPos;
    m_coarseBufferSurvivors = m_bufferSurvivors;
    m_fine = mult;
    m_fineLegs = 0;
    m_fineLegsClick = 0;

    int const coarseReach =
        impossible ? std::max(IMPOSSIBLE_SWEEP_TICKS, m_sweep) : m_sweep;

    std::string const why =
        impossible ? std::string("no alignment on the frame grid")
        : m_subframeAll->inner()
            ? fmt::format("window {}", m_coarseWindow)
            : fmt::format("tight window {}", m_coarseWindow);

    FWLOG(
        "[fw][click {}] {}, CBF split: {} slots/tick ({:.0f} Hz at {:.0f} "
        "TPS, {:.4f} ms), +/-{} ticks",
        m_index + 1, why, mult, static_cast<double>(mult) * m_baseTps,
        m_baseTps, 1000.0 / (m_baseTps * mult), coarseReach);

    // GucciBot (2026-10-23): for Faster sub-tick search, whether a shift died
    // inside the whole-frame window (its dead shifts are cleared just below).
    bool const coarseHoles =
        m_fastSub &&
        std::any_of(m_deadShifts.begin(), m_deadShifts.end(),
                    [this](int64_t d) { return d > this->plainLow() && d < this->plainHigh(); });

    m_phase = Phase::Nominal;
    m_shift = 0;
    m_low = 0;
    m_high = 0;
    m_validCount = 0;
    m_deadShifts.clear();
    m_bufferSurvivors = 0;
    m_negCounting = true;
    m_posCounting = true;
    m_nominalDied = false;
    m_deadRun = 0;
    m_bisect = m_subframeBisect->inner() && !m_fullRangeSweep->inner();
    m_scanning = m_bisect && impossible;
    m_islandSeed = 0;
    {
        int64_t const pct = std::clamp(m_subframeScanPercent->inner(), 1, 100);
        m_scanStep = std::max<int64_t>(1, mult * pct / 100);
        FWLOG(
            "[fw][click {}] {}: stride {} fine ticks ({}% of a frame), edges "
            "bisected",
            m_index + 1, m_scanning ? "island scan" : "edge walk", m_scanStep,
            pct);
    }
    m_maxNeg = std::min<int64_t>(m_maxNeg, coarseReach) * mult;
    m_maxPos = std::min<int64_t>(m_maxPos, coarseReach) * mult;
    if (impossible) {
        m_maxNeg = coarseReach * mult;
        m_maxPos = coarseReach * mult;
    }

    int64_t room = (static_cast<int64_t>(m_recorded) -
                    static_cast<int64_t>(m_branchFrame)) *
                       mult -
                   1;
    if (m_subtickMacro)
        room += std::llround(
            m_originalOffsets[m_samples[m_index].actionIndex] *
            static_cast<double>(mult));
    // GucciBot (2026-10-23): with the 2-player fixes in a 2-player level, the
    // deepest slot lands on the tick after the branch at the earliest. The
    // room above reaches onto the branch frame itself, and a click there (at
    // any fraction) belongs to a tick the restore has already played, so it
    // never fires: the frame order skips it, the old order stalled on it. Only
    // the island scan of a click no frame-grid timing survives goes that deep.
    // With an offset of its own the click stays one slot further off, so a
    // float rounding in placeSubtick can't put it back on that frame. Without
    // the 2-player fixes, as before.
    if (this->dispatchesByFrame()) {
        room = (static_cast<int64_t>(m_recorded) -
                static_cast<int64_t>(m_branchFrame) - 1) *
               mult;
        if (m_subtickMacro)
            room += std::max<int64_t>(
                0, static_cast<int64_t>(std::floor(
                       m_originalOffsets[m_samples[m_index].actionIndex] *
                       static_cast<double>(mult))) -
                       1);
    }
    m_maxNeg = std::min<int64_t>(m_maxNeg, std::max<int64_t>(room, 0));

    FWLOG("[fw][click {}] fine sweep range -{}..+{} fine ticks (branch {})",
          m_index + 1, m_maxNeg, m_maxPos, m_branchFrame);

    // GucciBot (2026-10-23): Faster sub-tick search (all of it off with the
    // switch off). Where slot 0 would only repeat the whole-frame nominal,
    // which survived, the pass goes on as if it had run and survived.
    this->planSubtickSeed(coarseHoles);
    if (m_fineNominalSkipped) {
        this->advanceSweep(true);
        return true;
    }

    this->beginShift(0);
    return true;
}

void FrameWindowAnalyzer::beginRecovery() {
    auto& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;

    size_t const recIdx = this->nextSampleFor(m_index);
    if (recIdx == NO_INDEX) {
        this->deadShift();  // GucciBot (2026-11-10): Ship Steering's last try
        return;
    }

    size_t const ai = m_samples[m_index].actionIndex;
    bool const thisP2 = m_samples[m_index].player2;

    int tickShift = m_shift;
    double fraction = 0.0;
    this->splitSlots(m_shift, tickShift, fraction);

    // Where the shift puts each action: the click and the rest of its
    // player's inputs moved with it, as in a Retime leg.
    auto const placed = [&](size_t k) {
        int64_t moved = static_cast<int64_t>(m_originalFrames[k]);
        moved += this->entryShift(k);  // GucciBot (2026-10-23): the 2-player fixes
        if (this->inRetimeTail(k, ai, thisP2)) moved += tickShift;
        return std::max<int64_t>(moved, 0);
    };

    // GucciBot (2026-10-23): the next input moves with its own release now,
    // and an offset that puts either of them on or past the action beside it
    // is skipped, as is offset 0 (the Retime leg that just died, played
    // again). The press used to move alone: once the offset passed the length
    // of its hold it landed after its own release, and playback fires actions
    // only in their order, so the replay stopped there - the button held, no
    // later input played - and the shift was judged on inputs nobody made.
    size_t const ni = m_samples[recIdx].actionIndex;
    size_t const niRel = this->pairedReleaseFor(ni);
    // GucciBot (2026-10-23): with the 2-player fixes in a 2-player level the
    // action beside it is the player's own (movesWith): the replay plays the
    // other player's at their frames whatever this does to the macro's order
    // (syncDispatch), so a rescue that passes the other player's click is
    // tried instead of skipped.
    bool const ownOnly = this->countsByPlayer();
    // GucciBot (2026-10-23): the other halves of the next input's pair and of
    // its release's (pairDualClicks) move with them; NO_INDEX without pairs.
    size_t const niPair = this->partnerOf(ni);
    size_t const niRelPair = this->partnerOf(niRel);
    auto const movesHere = [&](size_t k) {
        return k == ni || k == niRel || k == niPair || k == niRelPair ||
               this->inClickTick(k, ni);  // GucciBot (2026-11-16): groupTickPresses
    };
    auto const fits = [&](size_t m) {
        int64_t const at = placed(m) + m_recoveryOffset;
        if (at < 0) return false;
        for (size_t k = m; k-- > 0;) {
            if (movesHere(k)) continue;
            if (ownOnly && !this->movesWith(k, thisP2)) continue;
            if (at <= placed(k)) return false;
            break;
        }
        for (size_t k = m + 1; k < actions.size(); k++) {
            if (movesHere(k)) continue;
            if (ownOnly && !this->movesWith(k, thisP2)) continue;
            if (at >= placed(k)) return false;
            break;
        }
        return true;
    };
    // GucciBot (2026-10-23): the other halves too. They move with the next
    // input and its release (followPartner), and an import that writes a
    // tick's clicks one flag at a time keeps another input between a half
    // and its pair, so a half can pass an input its pair doesn't. Each is
    // checked against the actions beside it the same way. NO_INDEX without
    // pairs. nextDepRecovery checks the same, so the dependent pass rescues
    // what this does.
    while (m_recoveryOffset <= m_recovery &&
           (m_recoveryOffset == 0 || !fits(ni) ||
            (niRel != NO_INDEX && !fits(niRel)) ||
            (niPair != NO_INDEX && !fits(niPair)) ||
            (niRelPair != NO_INDEX && !fits(niRelPair))))
        m_recoveryOffset++;
    if (m_recoveryOffset > m_recovery) {
        this->deadShift();  // GucciBot (2026-11-10): Ship Steering's last try
        return;
    }

    cbf::Engine::get()->reset();
    this->restoreOffsets();

    if (!this->restoreToBranch()) return;
    this->openTrailLeg();  // GucciBot (2026-10-23): a leg starts, for the Leg Trail

    for (size_t k = 0; k < actions.size(); k++)
        actions[k].m_frame = static_cast<uint64_t>(placed(k));

    int64_t shifted =
        static_cast<int64_t>(m_recorded) + m_entryOffset + tickShift;
    if (m_subtickMacro && m_fine > 1)
        shifted = this->placeSubtick(ai, m_shift, m_entryOffset);
    else if (fraction > 0.0)
        cbf::Engine::get()->arm(
            static_cast<uint32_t>(std::max<int64_t>(shifted, 0)), fraction,
            this->cbfArmPlayer());  // GucciBot (2026-10-23): the 2-player fixes

    int64_t const nextShifted = static_cast<int64_t>(m_samples[recIdx].frame) +
                                m_entryOffset + tickShift + m_recoveryOffset;
    actions[ni].m_frame =
        static_cast<uint64_t>(std::max<int64_t>(nextShifted, 0));
    this->followPartner(ni);  // GucciBot (2026-10-23): the 2-player fixes
    if (niRel != NO_INDEX) {
        actions[niRel].m_frame =
            static_cast<uint64_t>(placed(niRel) + m_recoveryOffset);
        this->followPartner(niRel);  // GucciBot (2026-10-23): the 2-player fixes
    }
    this->syncDispatch(true);  // GucciBot (2026-10-23): the 2-player fixes

    // (Not with Check Past Next Input: this leg moves the next input itself,
    // so it already ends past it, where the main legs end with it on.)
    int64_t const recReach = this->legReach(ni, nextShifted, niRel);

    m_legPressFrame = static_cast<uint32_t>(std::max<int64_t>(shifted, 0));
    m_legPressBuffered = false;
    m_legPressSeen = false;
    m_testTarget =
        static_cast<uint32_t>(std::max<int64_t>(nextShifted + recReach, 0));
    m_testActive = true;
    m_recoveryActive = true;
    m_stageId = Stage::Recover;
    m_legCounter++;

    FWLOG("[fw][recover] click {} shift={:+d}: next input moved {:+d} to frame {}{}, target={}",
          m_index + 1, m_shift, m_recoveryOffset, nextShifted,
          niRel != NO_INDEX ? " with its release" : "", m_testTarget);
}

FrameWindowMark FrameWindowAnalyzer::buildMark() const {

    auto* pl = PlayLayer::get();
    float const levelLen =
        pl && pl->m_levelLength > 0.f ? pl->m_levelLength : 1.f;

    auto const& s = m_samples[m_index];

    int64_t low = m_low;
    int64_t high = m_high;
    int64_t maxNeg = m_maxNeg;
    int64_t maxPos = m_maxPos;
    bool nominalDied = m_nominalDied;

    FrameWindowMark mk;
    mk.frame = s.frame;
    mk.window =
        static_cast<int>(m_fine > 1 ? m_coarseWindow : m_validCount);
    if (m_fine > 1) {
        float const fineFrames = static_cast<float>(m_validCount) /
                                 static_cast<float>(m_fine);

        FWLOG(
            "[fw][click {}] CBF split, {} slots/tick: {} slots = {:.3f} "
            "frames ({:.3f} ms at {:.0f} TPS; whole-frame pass said {})",
            m_index + 1, m_fine, m_validCount, fineFrames,
            fineFrames / m_baseTps * 1000.0, m_baseTps, m_coarseWindow);

        bool tickAligned = m_coarseWindow > 0 && m_validCount > 1 &&
                           (m_validCount - 1) % m_fine == 0;
        // GucciBot (2026-11-16): Mid-tick edges stay sub-tick (experimental,
        // off by default). The count alone said tick-aligned; with this on,
        // the edges have to be on tick edges too.
        if (tickAligned && m_offTickEdges) {
            auto const onTick = [this](int64_t slot) {
                return ((slot % m_fine) + m_fine) % m_fine == 0;
            };
            if (!onTick(m_low) || !onTick(m_high)) {
                tickAligned = false;
                FWLOG("[fw][click {}] {} slots = a whole number of ticks, but the edges {}..{} are inside a "
                      "tick: keeping the sub-tick count (mid-tick edges)",
                      m_index + 1, m_validCount, m_low, m_high);
            }
        }
        if (tickAligned)
            FWLOG(
                "[fw][click {}] CBF adds nothing: edges tick-aligned ({} "
                "slots = {} ticks), keeping window {}",
                m_index + 1, m_validCount, (m_validCount - 1) / m_fine,
                m_coarseWindow);

        if (m_validCount > 0 && !tickAligned && m_fineLegs > 0) {
            mk.subframe = fineFrames;
            mk.cbf = true;
        } else {
            low = m_coarseLow;
            high = m_coarseHigh;
            maxNeg = m_coarseMaxNeg;
            maxPos = m_coarseMaxPos;
            nominalDied = m_coarseNominalDied;
        }
    }
    mk.low = low;
    mk.high = high;
    mk.clampedByNeighbour = m_clamped;
    int64_t const swept = maxNeg + maxPos + 1;
    int64_t const counted = m_fine > 1 && mk.cbf ? m_validCount : mk.window;
    mk.unbounded = swept > 0 && counted >= swept;
    mk.wide = m_hitMaxWindow;

    if (!nominalDied) {
        mk.saturatedLow = maxNeg > 0 && low <= -maxNeg;
        mk.saturatedHigh = maxPos > 0 && high >= maxPos;
        if ((mk.saturatedLow || mk.saturatedHigh) && !mk.unbounded)
            FWWARN(
                "[fw][click {}] window {}..{} on the sweep limit ({}{}{}): "
                "{} is a floor, raise Search Distance",
                m_index + 1, low, high, mk.saturatedLow ? "-" : "",
                mk.saturatedLow && mk.saturatedHigh ? " and " : "",
                mk.saturatedHigh ? "+" : "",
                mk.subframe > 0.f ? this->formatSubframe(mk.subframe)
                                  : std::to_string(mk.window));
    }
    mk.splitWindow = m_splitWindow;
    mk.splitShift = static_cast<int>(m_splitShift);
    mk.splitChecked = !m_bisect;

    mk.player2 = s.player2;
    mk.release = s.release;
    mk.gamemode = s.gamemode;
    mk.setupGroup =
        m_index < m_inSetupGroup.size() && m_inSetupGroup[m_index];
    if (m_index < m_setupRange.size()) {
        mk.setupLow = m_setupRange[m_index].first;
        mk.setupHigh = m_setupRange[m_index].second;
    }
    {
        float const frames =
            mk.subframe > 0.f ? mk.subframe : static_cast<float>(mk.window);
        mk.hz = frames > 0.f
                    ? std::min<int64_t>(std::llround(m_baseTps / frames),
                                        MAX_CBF_HZ)
                    : 0;
    }
    bool const provenImpossible =
        m_fine > 1 && m_validCount == 0 && this->captureDiedInSpan();
    mk.desynced = nominalDied && mk.subframe <= 0.f && !provenImpossible;
    mk.hidden = mk.desynced && this->captureDiedInSpan();
    if (mk.hidden)
        FWLOG(
            "[fw][click {}] no indicator: checkpoint inside the noclipped "
            "region (capture died at {})",
            m_index + 1, this->captureDeathInSpan());
    if (provenImpossible)
        FWLOG(
            "[fw][click {}] IMPOSSIBLE: nothing survives on the grid or at "
            "{} slots/tick across +/-{} ticks",
            m_index + 1, m_fine, maxNeg / std::max<int64_t>(1, m_fine));
    mk.position = s.position;
    mk.percent = std::clamp(s.position.x / levelLen * 100.f, 0.f, 100.f);

    return mk;
}

void FrameWindowAnalyzer::finishClick() {
    if (!m_entryActive && this->startSubframeProbe()) return;

    FrameWindowMark mk = this->buildMark();

    // GucciBot (2026-11-10): Ship Steering. A whole-frame mark notes its
    // steered shifts; after a sub-tick pass (run from the plain band), the
    // steered whole-frame window stands when it is the wider one.
    if (!m_entryActive && m_steerSaves > 0) {
        if (m_fine <= 1) {
            mk.steered = true;
            mk.steerSaved = m_steerSaves;
            mk.havePlain = true;
            mk.plainLow = this->plainLow();
            mk.plainHigh = this->plainHigh();
        } else if (m_haveSteeredMark) {
            float const fine = mk.subframe > 0.f ? mk.subframe : static_cast<float>(mk.window);
            if (static_cast<float>(m_steeredMark.window) > fine) {
                if (m_steerMerge && mk.cbf && mk.subframe > 0.f) {
                    // GucciBot (2026-11-16): Steered sub-tick windows
                    // (experimental, off by default). Each side's further
                    // edge, in slots: the sub-tick pass's, or the steered
                    // whole-frame one's. The plain band is the sub-tick one.
                    int64_t const lo = std::min<int64_t>(mk.low, m_steeredMark.low * m_fine);
                    int64_t const hi = std::max<int64_t>(mk.high, m_steeredMark.high * m_fine);
                    float const merged = static_cast<float>(hi - lo + 1) / static_cast<float>(m_fine);
                    FWLOG("[fw][click {}] steered window {} ({}..{}) and sub-tick {:.3f} ({}..{} slots) "
                          "merged: {}..{} slots = {:.3f}",
                          m_index + 1, m_steeredMark.window, m_steeredMark.low, m_steeredMark.high, fine,
                          mk.low, mk.high, lo, hi, merged);
                    mk.havePlain = true;
                    mk.plainLow = mk.low;
                    mk.plainHigh = mk.high;
                    mk.low = lo;
                    mk.high = hi;
                    mk.subframe = merged;
                    mk.window = m_steeredMark.window;
                    mk.steered = true;
                    mk.steerSaved = m_steerSaves;
                    mk.hz = merged > 0.f ? std::min<int64_t>(std::llround(m_baseTps / merged), MAX_CBF_HZ) : 0;
                } else {
                    FWLOG("[fw][click {}] steered window {} is wider than the sub-tick pass's {:.3f}, keeping it",
                          m_index + 1, m_steeredMark.window, fine);
                    mk = m_steeredMark;
                }
            }
        }
    }

    // GucciBot (2026-10-23): what this input's sub-tick pass cost, and how
    // it searched (Faster sub-tick search).
    if (m_fine > 1)
        FWLOG("[fw][click {}] sub-tick search: {} legs, {}", m_index + 1,
              m_fineLegsClick, this->describeSubtickSearch());

    if (m_desyncPending) {
        if (!mk.desynced) m_desynced = std::max(0, m_desynced - 1);
        m_desyncPending = false;
    }

    if (!m_entryActive && !m_entryDone && m_index < m_sampleBand.size())
        m_sampleBand[m_index] = {
            static_cast<int>(m_fine > 1 ? m_coarseLow : this->plainLow()),
            static_cast<int>(m_fine > 1 ? m_coarseHigh : this->plainHigh())};
    // GucciBot (2026-10-23): a wide mark's low and high are where its count
    // stopped at Max Window, one side only, so the next click's entry sweep
    // isn't pinned to them: no band, no entries.
    if (mk.wide && !m_entryActive && !m_entryDone &&
        m_index < m_sampleBand.size())
        m_sampleBand[m_index] = {0, 0};

    if (this->advanceEntryPass(mk)) return;

    if (m_entryDone) {
        mk = m_entryMark;
        if (m_entryMin != m_entryMax) {
            mk.setupLow = m_entryMin;
            mk.setupHigh = m_entryMax;
            FWLOG(
                "[fw][entry] click {}: window {}..{} depending on the "
                "previous input's timing{}",
                m_index + 1, m_entryMin, m_entryMax,
                m_entryFailed ? " (one entry fails outright)" : "");
        } else if (m_entryFailed) {
            FWLOG(
                "[fw][entry] click {}: window stays {}, the other entry "
                "fails outright",
                m_index + 1, m_entryMin);
        }
    }

    if (m_fine <= 1 || mk.cbf) {
        std::vector<int64_t> holes;
        for (int64_t dead : m_deadShifts)
            if (dead > mk.low && dead < mk.high) holes.push_back(dead);

        if (!holes.empty()) {
            std::sort(holes.begin(), holes.end());
            std::string list;
            for (size_t i = 0; i < holes.size() && i < 8; i++)
                list += fmt::format("{}{:+d}", i ? ", " : "", holes[i]);
            if (holes.size() > 8) list += ", ...";

            mk.solid = false;
            mk.holes = static_cast<int>(holes.size());

            int64_t runLo = mk.low;
            int64_t runHi = mk.high;
            for (int64_t h : holes) {
                if (h < 0 && h + 1 > runLo) runLo = h + 1;
                if (h > 0 && h - 1 < runHi) runHi = h - 1;
            }

            FWWARN(
                "[fw][click {}] window {}..{} NOT SOLID: {} sampled "
                "offset(s) died ({}), span {} is an upper bound, unbroken run "
                "{}..{} = {} slots",
                m_index + 1, mk.low, mk.high, holes.size(), list,
                mk.high - mk.low + 1, runLo, runHi, runHi - runLo + 1);
        }
    }


    int const bufferSurvivors =
        m_fine > 1 ? m_coarseBufferSurvivors : m_bufferSurvivors;

    mk.bufferAssisted = bufferSurvivors > 0;
    if (bufferSurvivors > 0) {
        char const gm = m_samples[m_index].gamemode;
        bool const heldThrust = gm == 'R' || gm == 'H' || gm == 'W' ||
                                gm == 'V';
        FWWARN(
            "[fw][click {}] {} offset(s) survived only as isolated shifts, "
            "rest of the macro left at recorded timing{}",
            m_index + 1, bufferSurvivors,
            heldThrust
                ? fmt::format(", gamemode {} holds for thrust, check by eye",
                              gm)
                : "");
    }

    FWLOG(
        "[fw][click {}] RESULT window={} low={} high={} clamped={} desync={} "
        "subframe={:.3f} solid={} holes={} split={} splitAt={:+d} satLow={} satHigh={} unbounded={} "
        "wide={} cbf={} fine={} gm={} bufAsst={} hz={} pos=({:.1f},{:.1f}) {:.2f}% "
        "trust={}",
        m_index + 1, mk.window, mk.low, mk.high, mk.clampedByNeighbour,
        mk.desynced, mk.subframe, mk.solid, mk.holes,
        mk.splitChecked ? (mk.splitWindow ? "true" : "false") : "unchecked",
        mk.splitShift, mk.saturatedLow,
        mk.saturatedHigh, mk.unbounded, mk.wide, mk.cbf, m_fine, mk.gamemode,
        mk.bufferAssisted, mk.hz, mk.position.x, mk.position.y, mk.percent,
        mk.desynced          ? "none (desynced)"
        : mk.window <= 0 && !(mk.subframe > 0.f)
                             ? "IMPOSSIBLE (nothing survives)"
        : mk.splitWindow     ? "MACRO-RELATIVE (works outside the band)"
        : !mk.splitChecked   ? "bisected (band assumed contiguous)"
        : !mk.solid          ? "UPPER BOUND (band has holes)"
        : mk.wide            ? "FLOOR (stopped at Max Window)"
        : (mk.saturatedLow || mk.saturatedHigh)
                             ? "FLOOR (edge on sweep limit)"
        : mk.bufferAssisted  ? "buffer-assisted (input moved alone)"
                             : "exact to sampling resolution");
    // GucciBot (2026-11-10): Ship Steering, on its own line (the RESULT line
    // stays as scripts read it).
    if (mk.steered) {
        m_steerTot.wider++;
        // The mark's own plain band (2026-11-19): after a sub-tick pass
        // m_low/m_high are in slots while m_plainLow/High are whole frames,
        // so plainLow()/plainHigh() mixed the two in this line. In slots only
        // for a merged steered sub-tick mark (mk.cbf).
        FWLOG("[fw][click {}] steered={} (ship steering saved {} shift(s)), plain band {}..{}{}", m_index + 1,
              mk.steerSaved, mk.steerSaved, mk.havePlain ? mk.plainLow : this->plainLow(),
              mk.havePlain ? mk.plainHigh : this->plainHigh(), mk.cbf ? " slots" : "");
    }

    if (mk.window <= 0) m_noclipNextAdvance = true;

    // GucciBot (2026-12-27): visual difficulty.
    std::copy(m_hits, m_hits + 2, mk.hits);
    mk.hitsKnown = m_forTotal;

    m_results.push_back(mk);
    if (mk.desynced)
        m_skipped++;
    else
        m_measured++;

    this->nextClick();
}

bool FrameWindowAnalyzer::advanceEntryPass(FrameWindowMark const& mk) {
    if (!m_entrySweep->inner()) return false;

    // GucciBot (2026-11-10): the plain count (Ship Steering aside).
    int const window = static_cast<int>(
        m_fine > 1 ? m_coarseWindow : m_entryActive ? m_validCount : this->plainValid());

    if (!m_entryActive) {
        if (m_entryDone) return false;
        if (m_index == 0) return false;
        if (mk.desynced) return false;
        // GucciBot (2026-10-23): a wide click (Max Window) isn't a tight
        // one, whatever the threshold.
        if (mk.wide) return false;
        // GucciBot (2026-11-10): nor a steered one (Ship Steering). Entry
        // legs count plainly, so its "Can be from X to Y" would stand beside
        // a steered window it doesn't contain.
        if (mk.steered) {
            FWLOG("[fw][entry] click {}: steered, no entry sweep (its entries would count without steering)",
                  m_index + 1);
            return false;
        }
        if (window <= 0) return false;
        if (window > std::max(0, m_tightThreshold->inner())) return false;

        size_t const prev = m_index - 1;
        if (prev >= m_sampleBand.size()) return false;
        if (m_samples[prev].player2 != m_samples[m_index].player2) return false;

        int const lo = std::clamp(m_sampleBand[prev].first, -m_sweep, 0);
        int const hi = std::clamp(m_sampleBand[prev].second, 0, m_sweep);

        m_entryQueue.clear();
        if (lo < 0) m_entryQueue.push_back(lo);
        if (hi > 0) m_entryQueue.push_back(hi);
        if (m_entryQueue.empty()) return false;

        m_entryPrevAi = m_samples[prev].actionIndex;

        int64_t const back =
            static_cast<int64_t>(m_samples[prev].frame) + lo - 1;
        m_entryBranch = static_cast<uint32_t>(std::max<int64_t>(back, 0));

        m_entryMark = mk;
        m_entryMin = window;
        m_entryMax = window;
        m_entryFailed = false;
        m_entryActive = true;

        FWLOG(
            "[fw][entry] click {}: window {}, re-testing with the previous "
            "input pinned at {:+d} and {:+d} (branch {})",
            m_index + 1, window, lo, hi, m_entryBranch);
    } else if (window > 0) {
        m_entryMin = std::min(m_entryMin, window);
        m_entryMax = std::max(m_entryMax, window);
        FWLOG("[fw][entry] click {}: previous at {:+d} gives window {}",
              m_index + 1, m_entryOffset, window);
    } else {
        m_entryFailed = true;
        FWLOG(
            "[fw][entry] click {}: previous at {:+d} makes this impossible, "
            "left out of the span",
            m_index + 1, m_entryOffset);
    }

    if (m_entryQueue.empty()) {
        m_entryActive = false;
        m_entryDone = true;
        m_entryOffset = 0;
        return false;
    }

    m_entryOffset = m_entryQueue.back();
    m_entryQueue.pop_back();

    m_phase = Phase::Nominal;
    m_shift = 0;
    m_low = 0;
    m_high = 0;
    m_validCount = 0;
    m_hitMaxWindow = false;
    m_deadShifts.clear();
    m_bufferSurvivors = 0;
    m_bisect = false;
    m_scanning = false;
    m_islandSeed = 0;
    // GucciBot (2026-10-23): an entry pass is whole-frame only.
    this->clearSubtickSeed();
    m_negCounting = true;
    m_posCounting = true;
    m_nominalDied = false;
    m_deadRun = 0;
    m_splitWindow = false;
    m_splitShift = 0;
    m_forceFullSweep = false;
    m_fine = 1;
    m_coarseWindow = 0;
    m_coarseBufferSurvivors = 0;
    m_tickBuffered.clear();
    m_fineCrossedNeighbour = false;
    m_testActive = false;
    m_recoveryActive = false;
    m_bufferTried = false;
    m_maxNeg = std::min<int64_t>(m_maxNeg, m_sweep);
    m_maxPos = std::min<int64_t>(m_maxPos, m_sweep);
    cbf::Engine::get()->reset();

    m_branchFrame = m_entryBranch;
    this->releaseCheckpoint();
    m_stageId = Stage::Rewind;
    return true;
}

void FrameWindowAnalyzer::abortClick(char const* why) {
    FWWARN("[fw][click {}] NOT MEASURED @ frame {}: {}", m_index + 1,
              m_recorded, why);
    m_skipped++;
    this->noteSkipped();
    this->nextClick();
}

void FrameWindowAnalyzer::noteSkipped() {
    if (m_index < m_samples.size()) {
        auto const& s = m_samples[m_index];
        m_skippedKeys.push_back(resumeKey(s.frame, s.player2, s.release));
    }
}

bool FrameWindowAnalyzer::inProbeRange(size_t index) const {
    if (!m_partial) return true;
    // GucciBot (2026-11-15): a Continue's own list (buildResumeMask).
    if (m_resume && index < m_probeMask.size()) return m_probeMask[index] != 0;
    uint32_t const frame = m_samples[index].frame;
    if (frame < m_probeFrom || frame > m_probeTo) return false;
    auto const& s = m_samples[index];
    return !m_resume || !this->resumeCounted(s.frame, s.player2, s.release);
}

// GucciBot (2026-11-15): the inputs a Continue measures: every one from its
// start that has no window yet. An input counted out of order (a range, the
// practice count of the last few, a window typed by hand) keeps its window and
// isn't measured again. A setup group (joint setup sweep) that has one of
// them is measured whole, from its first input, so a run that stopped inside
// one counts it as one again rather than its rest one by one without the
// joint search; its inputs that had windows get the new ones (mergeKept).
void FrameWindowAnalyzer::buildResumeMask() {
    m_probeMask.assign(m_samples.size(), 0);
    size_t count = 0;
    for (size_t i = 0; i < m_samples.size(); i++) {
        auto const& s = m_samples[i];
        bool const want = s.frame >= m_probeFrom && s.frame <= m_probeTo &&
                          !this->resumeCounted(s.frame, s.player2, s.release);
        m_probeMask[i] = want ? 1 : 0;
    }
    size_t regrouped = 0;
    for (auto const& g : m_setupGroups) {
        size_t const end = std::min(g.first + g.count, m_probeMask.size());
        bool any = false;
        for (size_t i = g.first; i < end; i++) any |= m_probeMask[i] != 0;
        if (!any) continue;
        for (size_t i = g.first; i < end; i++) {
            if (!m_probeMask[i]) regrouped++;
            m_probeMask[i] = 1;
        }
    }
    for (char const c : m_probeMask) count += c ? 1 : 0;
    FWLOG("[fw][resume] continuing from click {}: {} of {} input(s) to measure, {} window(s) kept, {} counted "
          "again with their setup group",
          m_resumeNumber, count, m_samples.size(), m_keptResults.size(), regrouped);
}

bool FrameWindowAnalyzer::probeTimeLeft(double& seconds, bool& capped) const {
    seconds = 0.0;
    capped = false;
    if (!m_running || m_stage != "probe" || m_index >= m_samples.size()) return false;
    size_t done = 0, left = 0;
    for (size_t i = m_probeStartIndex; i < m_samples.size(); i++) {
        if (!this->inProbeRange(i)) continue;
        if (i < m_index)
            done++;
        else
            left++;
    }
    // Timed from the end of the stage's first input: that one carries the
    // stage's own start (on KOCMOC it took 15 s where the next took 2 to 3,
    // and a guess that counted it came out 3 to 5 times too long).
    if (done < 2 || m_probeFirstDoneAt == Clock::time_point{}) return false;
    auto const now = Clock::now();
    double const spent = std::chrono::duration<double>(now - m_probeFirstDoneAt).count();
    seconds = spent / static_cast<double>(done - 1) * static_cast<double>(left);
    if (int const cap = SLSettings::get()->frameWindow.timeCapMinutes; cap > 0) {
        double const toCap =
            cap * 60.0 - std::chrono::duration<double>(now - m_runStart).count();
        if (toCap < seconds) {
            seconds = std::max(0.0, toCap);
            capped = true;
        }
    }
    return true;
}

size_t FrameWindowAnalyzer::probeTotal() const {
    if (!m_partial) return m_samples.size();
    size_t n = 0;
    for (size_t i = 0; i < m_samples.size(); i++)
        if (this->inProbeRange(i)) n++;
    return n;
}

void FrameWindowAnalyzer::mergeOld(std::vector<FrameWindowMark>& results,
                                   std::vector<FrameWindowMark> const& old) {
    auto fresh = std::move(results);
    results.clear();

    for (auto const& mk0 : old) {
        bool const replaced =
            std::any_of(fresh.begin(), fresh.end(), [&](auto const& mk) {
                return mk.frame == mk0.frame && mk.player2 == mk0.player2 &&
                       mk.release == mk0.release;
            });
        if (!replaced) results.push_back(mk0);
    }
    results.insert(results.end(), fresh.begin(), fresh.end());
    std::stable_sort(results.begin(), results.end(),
                     [](auto const& a, auto const& b) {
                         return a.frame < b.frame;
                     });
}

void FrameWindowAnalyzer::mergeKept() {
    mergeOld(m_results, m_keptResults);

    // (The messages come back in putBackMessages, after the typed windows.)
    m_keptResults.clear();
    m_partial = false;
    m_probeFrom = 0;
    m_probeTo = UINT32_MAX;

    m_generation++;
    this->resetDisplay();
}

// GucciBot (2026-11-15): Calculate never loses a long run (a user's 7-hour
// run, saved mid-run and the PC shut off: the windows file then held only what
// it had counted, or, from -s on, nothing new at all).
uint32_t FrameWindowAnalyzer::stopFrame() const {
    if (!m_running || m_stageId == Stage::Capture || m_mid.on) return 0;
    if (m_stageId == Stage::Dependent || m_stageId == Stage::Suggest ||
        m_index >= m_samples.size())
        return UINT32_MAX;
    return m_samples[m_index].frame;
}

// A whole run, or a Continue counting an older run's windows again, says where
// it stopped when it kept older windows past there, and nothing when it went
// to the end. One stopped before it counted anything (the capture pass) leaves
// what was there. A range leaves it too: it only counts its own inputs.
uint32_t FrameWindowAnalyzer::recountAfter(bool carried, uint32_t stopAt) const {
    if (stopAt == 0) return m_recountFrom;
    if (m_partial && !m_resume) return m_recountFrom;
    return carried ? stopAt : UINT32_MAX;
}

void FrameWindowAnalyzer::keptCounts(std::vector<FrameWindowMark> const& fresh,
                                     std::vector<FrameWindowMark> const& old,
                                     std::vector<uint64_t> const& tried, int& measured,
                                     int& skipped) {
    measured = 0;
    skipped = 0;
    for (auto const& mk0 : old) {
        bool const replaced = std::any_of(fresh.begin(), fresh.end(), [&](auto const& mk) {
            return mk.frame == mk0.frame && mk.player2 == mk0.player2 && mk.release == mk0.release;
        });
        bool const triedHere =
            std::find(tried.begin(), tried.end(), resumeKey(mk0.frame, mk0.player2, mk0.release)) != tried.end();
        if (replaced || triedHere || (mk0.manual && !mk0.hadAuto)) continue;
        if (mk0.desynced)
            skipped++;
        else
            measured++;
    }
}

void FrameWindowAnalyzer::runSnapshot(std::vector<FrameWindowMark>& marks,
                                      std::vector<FrameWindowMessage>& messages,
                                      uint32_t& recountFrom, int* keptMeasured,
                                      int* keptSkipped) const {
    uint32_t const stopAt = this->stopFrame();
    marks = m_results;
    auto old = m_keptResults;
    bool carried = false;
    for (auto const& mk : m_recountOld)
        if (mk.frame >= stopAt) {
            old.push_back(mk);
            carried = true;
        }
    if (keptMeasured && keptSkipped) {
        if (m_partial || carried)
            keptCounts(m_results, old, m_skippedKeys, *keptMeasured, *keptSkipped);
        else
            *keptMeasured = *keptSkipped = 0;
    }
    mergeOld(marks, old);
    applyManual(marks, m_manualKept);
    messages = m_keptMessages;
    reanchorIn(messages, marks, m_keptMessageAnchors);
    recountFrom = this->recountAfter(carried, stopAt);
}

void FrameWindowAnalyzer::nextClick() {
    // GucciBot (2026-11-18): when the probe stage's first input was done
    // (probeTimeLeft).
    if (m_stage == "probe" && m_probeFirstDoneAt == Clock::time_point{})
        m_probeFirstDoneAt = Clock::now();
    m_index++;
    while (m_index < m_samples.size() && !this->inProbeRange(m_index))
        m_index++;
    if (m_index >= m_samples.size()) {
        std::string msg =
            fmt::format("Measured {} of {} inputs.", m_measured,
                        m_measured + m_skipped);
        if (m_skipped > 0)
            msg += fmt::format(" {} could not be measured.", m_skipped);
        if (m_filtered > 0)
            msg += fmt::format(" {} were filtered out before probing.",
                               m_filtered);
        // GucciBot (2026-11-15): a Continue's count is of the inputs it
        // took on, with the windows from before kept beside them.
        if (m_resume) {
            msg = fmt::format("Continued from click {}. ", m_resumeNumber) + msg;
            // (None after a run that stopped before its first click.)
            if (!m_keptResults.empty())
                msg += fmt::format(" The {} window(s) counted before are kept.", m_keptResults.size());
        }
        if (m_dependentSearch->inner() && this->beginDependentPass(msg))
            return;
        // GucciBot: Juice's count for the suspicious clicks, after the strict one.
        if (this->beginSuggestPass(msg))
            return;
        this->finish(std::move(msg), true);
        return;
    }
    this->beginClick();
    m_stageId = Stage::Rewind;
}

void FrameWindowAnalyzer::finish(std::string message, bool ok) {
    // GucciBot (2026-10-23): the Leg Trail is only for while a run counts.
    this->dropLegTrail();
    // GucciBot (2026-12-27): the middle path, however it ended: the macro gets
    // its own timing back, and its windows stay as they were (a whole run
    // stopped before it counted anything).
    if (m_mid.on) {
        if (m_mid.original.size() == m_originalFrames.size()) m_originalFrames = m_mid.original;
        m_captureNoclip = false;
        m_stoppedShort = true;
        m_stopAt = 0;
        m_midEnded = true;
        m_mid = {};
    }
    // GucciBot (2026-11-10): Ship Steering's totals, and nothing left armed.
    if (m_steerOn)
        FWLOG("[fw][steer][total] armed={} short={} early={} nomodel={} skipped={} legs={} saved={} lost={} "
              "handbacks={} forced={} taps={} ticks={} reordered={} steeredInputs={}",
              m_steerTot.armed, m_steerTot.shortLegs, m_steerTot.early, m_steerTot.nomodel, m_steerTot.skipped,
              m_steerTot.saved + m_steerTot.lost, m_steerTot.saved, m_steerTot.lost, m_steerTot.handbacks,
              m_steerTot.forced, m_steerTot.taps, m_steerTot.ticks, m_steerTot.reordered, m_steerTot.wider);
    this->clearSteer();
    // If the capture pass died, it carried on with noclip so the rest of the
    // macro still gets counted. The tests themselves can die (m_noclip is off
    // for them), so the clicks before that spot count as usual; one whose own
    // test runs through it gets no window (captureDiedInSpan), and those after
    // it are counted from a path no real attempt takes. GucciBot (2026-12-21):
    // this said that no window meant anything and "the macro itself is fine",
    // from when the tests couldn't die either. A macro that simply dies there
    // was told so too.
    if (m_captureNoclip) {
        ok = false;
        message =
            fmt::format(
                "Your macro died{} while Calculate played it through, so clicks "
                "from about there on can be wrong or missing. If it normally "
                "gets past that spot, set Tick batch to 1 (Advanced, Speed) and "
                "run it again. ",
                m_captureDeaths.empty()
                    ? std::string{}
                    : fmt::format(" at frame {}", m_captureDeaths.front())) +
            message;
    }
    // GucciBot (2026-10-23): taken after the capture check above, not before
    // it, so a run measured on a player that couldn't die doesn't read as a
    // clean finish (the page, its notification and Save On Finish ask this).
    m_lastOk = ok;
    auto bot = Bot::get();
    auto& updater = bot->updater();
    auto& rs = bot->replaySystem();
    auto& pf = bot->practiceFix();

    {
        int notSolid = 0, saturated = 0, unbounded = 0, desynced = 0,
            bufferAssisted = 0, cbf = 0, split = 0, wide = 0;
        for (auto const& mk : m_results) {
            if (mk.desynced) { desynced++; continue; }
            if (!mk.solid) notSolid++;
            if (mk.saturatedLow || mk.saturatedHigh) saturated++;
            if (mk.unbounded) unbounded++;
            if (mk.wide) wide++;
            if (mk.bufferAssisted) bufferAssisted++;
            if (mk.splitWindow) split++;
            if (mk.cbf) cbf++;
        }
        auto const& lg = [&](int n) { return n ? "WARN" : "ok"; };
        log::info(
            "[fw][audit] {} marks: {} desynced, {} not solid [{}], {} on the "
            "sweep limit [{}], {} split [{}], {} unbounded, {} wide, {} buffer-assisted, "
            "{} sub-tick measured. Fine legs crossed a neighbouring input: {} [{}]. "
            "stepBatch={} inputHz={} sweep={} maxWindow={} horizon={} slack={} "
            "pastNext={} tps={:.0f} twoPlayerFixes={}",
            m_results.size(), desynced, notSolid, lg(notSolid), saturated,
            lg(saturated), split, lg(split), unbounded, wide, bufferAssisted, cbf,
            m_fineCrossedNeighbour, lg(m_fineCrossedNeighbour ? 1 : 0),
            this->stepBatch(), m_cbfInputHz->inner(), m_sweep, m_maxWin,
            m_horizon, m_slack_, m_pastNext, m_baseTps, m_twoPlayer);
    }

    // The analyzer shifts the real macro's action frames to probe them and
    // puts them back here. If that ever fails to land, the macro is left
    // retimed in memory and every later playback dies at the same place --
    // surviving a level exit, because leaving the level does not reload the
    // macro. That is hard to tell apart from a real macro bug by feel, so it
    // is checked and reported rather than assumed.
    auto& actions = rs.m_actionAtom.m_actions;
    if (actions.size() != m_originalFrames.size()) {
        FWWARN(
            "[fw][restore-macro] MACRO LEFT SHIFTED: {} actions but {} saved "
            "originals, so the probe shifts could not be undone. Reload the "
            "macro before playing it",
            actions.size(), m_originalFrames.size());
    } else {
        int moved = 0;
        for (size_t i = 0; i < actions.size(); i++) {
            if (actions[i].m_frame != m_originalFrames[i]) moved++;
            actions[i].m_frame = m_originalFrames[i];
        }
        auto const line = fmt::format(
            "[fw][restore-macro] {} action(s) still shifted at finish, all put "
            "back; first frame now {}",
            moved, actions.empty() ? 0ull : (unsigned long long)actions[0].m_frame);
        log::info("{}", line);
        fwFileLog(line);
    }
    this->restoreOffsets();

    this->releaseCheckpoint();

    pf.clearStoredFrames();
    pf.removeAll();

    // m_running is cleared before this reset, not after it. analyzerOwnsRun()
    // is literally frameWindow().running(), and several engine paths branch on
    // it -- including onReset's input-index rule, which uses a strict
    // frame > respawn while the analyzer owns the run. This is the reset that
    // hands the level back for normal play, so it has to run under normal
    // rules; with it inside the run, a macro whose first input sits on frame 0
    // would come back with that input skipped.
    //
    // GucciBot (2026-10-23): the same for the 2-player fixes' dispatch order:
    // gone before that reset, so normal play hands actions out as it always
    // did. Every way a run ends comes through here (Cancel too).
    rs.clearDispatchOrder();
    m_dispatchLegArmed = false;
    m_partner.clear();
    m_tickLead.clear();  // GucciBot (2026-11-16): groupTickPresses
    m_tickLast.clear();
    m_running = false;
    m_stageId = Stage::Idle;

    if (auto* pl = PlayLayer::get()) {
        pl->resetLevel();
        rs.onReset(0);
    }

    m_fine = 1;
    cbf::Engine::get()->reset();

    updater.m_canDie = m_savedCanDie;
    updater.m_expectsDeath = m_savedExpectsDeath;
    updater.m_predicting = false;
    updater.setPaused(m_wasPaused);
    this->unmuteAudio();

    bot->trailBuffer().loadSamples(m_trailP1, m_trailP2);
    m_trailP1.clear();
    m_trailP2.clear();

    // GucciBot (2026-11-15): a range or Continue run's results hold every
    // window from before it once merged, so one stopped by Cancel or by
    // leaving the level can be saved without losing any (shell.cpp,
    // saveAcResultsAfterRun). Not one whose capture died: its windows are
    // pinned to the search distance.
    //
    // GucciBot (2026-11-15, later): any run stopped short keeps, for the
    // inputs it hadn't reached, the older windows it was counting again
    // (m_recountOld: a whole run's, or a Continue's past the run before it),
    // and says where it stopped (recountFrom), so Continue counts those again
    // and the finished windows are a whole run's. A whole run stopped by
    // Cancel or by leaving the level used to put the saved file back instead,
    // which dropped everything it had counted.
    bool carried = false;
    uint32_t const stopAt = m_stoppedShort ? m_stopAt : UINT32_MAX;
    if (m_stoppedShort && !m_captureNoclip)
        for (auto const& mk : m_recountOld)
            if (mk.frame >= stopAt) {
                m_keptResults.push_back(mk);
                carried = true;
            }
    m_recountOld.clear();
    if (!m_captureNoclip) m_recountFrom = this->recountAfter(carried, stopAt);
    // GucciBot (2026-11-15): every input counted again by this build.
    // (Stopped in the ~N or suggestion passes, every input's window was
    // counted again already: stopAt is UINT32_MAX there.)
    if (m_recounting && !m_captureNoclip && (m_stoppedShort ? m_stopAt == UINT32_MAX : ok))
        m_olderP2Count = false;
    // GucciBot (2026-11-17): the Ignore Damage mark, only by a whole run that
    // counted every input again: then no older window is left. (A Continue
    // keeps the mark even when it finishes: the windows before it may be
    // the marked run's.)
    if (!m_partial && m_recounting && !m_captureNoclip &&
        (m_stoppedShort ? m_stopAt == UINT32_MAX : ok))
        m_gdIgnoreDamage = m_gdIgnoreDamageSeen;
    m_gdIgnoreDamageSeen = false;
    m_recounting = false;
    m_lastKeptOthers =
        !m_captureNoclip && (m_stoppedShort || (m_partial && ok));
    bool const resumed = m_resume && m_partial;
    // GucciBot (2026-11-18): the totals are the file's, not only this run's.
    // A range run (finished, canceled or stopped by leaving the level) and a
    // whole run stopped short keep the older windows of the inputs they didn't
    // count, and saved "measured" as the run's own count beside them: a
    // 400-window file came back saying 2 measured after a 2-input range was
    // canceled (2026-11-18 test pass, S5). Those kept windows count again, as
    // a Continue's do below. (An input the older run couldn't measure at all
    // left no window, so it can't be counted back into "skipped".)
    // (2026-11-18 review: a Continue too, from the windows it keeps, in place
    // of the count from before it, which held the windows past where the run
    // before it stopped, counted again here: 400 inputs came out 700.)
    if ((m_partial || carried) && (!m_captureNoclip || resumed)) {
        int keptMeasured = 0, keptSkipped = 0;
        keptCounts(m_results, m_keptResults, m_skippedKeys, keptMeasured, keptSkipped);
        m_measured += keptMeasured;
        m_skipped += keptSkipped;
    }
    m_skippedKeys.clear();
    if (m_partial || carried) this->mergeKept();
    // The counts from before a Continue, back with their windows. (Its own
    // "not measured" stay its own: those from before were tried again.)
    if (resumed) m_desynced += m_resumePrevDesynced;
    m_resume = false;
    m_resumeKeys.clear();
    m_probeMask.clear();
    m_resumePrevDesynced = 0;
    m_probeStartIndex = 0;
    this->reapplyManual();
    this->putBackMessages();

    // Written straight to the file, not through FWLOG. FWLOG is gated on
    // the verbose toggle, and this one line is the summary of the whole run --
    // it is the first thing anyone reads when a run is questioned, so it must
    // be in guccibot_fw.log unconditionally. It went through plain log::info
    // until 2026-09-21, which meant it only ever reached Geode's console log,
    // and that is not persisted on Nigel's machine: the file showed 11 starts
    // and 0 finishes, which reads exactly like every run hanging.
    {
        // GucciBot (2026-10-23): fineLegs, the sub-tick legs among them.
        auto const fin_ = fmt::format(
            "[fw][finish] ok={} measured={} skipped={} desynced={} legs={} "
            "fineLegs={} fastSubtick={} msg={}",
            ok, m_measured, m_skipped, m_desynced, m_legCounter, m_fineLegsRun,
            m_fastSub, message);
        log::info("{}", fin_);
        fwFileLog(fin_, true);  // flushed: the end of every run is on disk
    }

    // What went to guccibot_fw.log alone this run, said once in Geode's log.
    {
        int const kills = Bot::get()->trailBuffer().endQuietKills();
        if (g_fwFileOnlyLines > 0 || kills > 0)
            log::info("[fw] this run wrote {} detail line(s) to guccibot_fw.log only, {} of them deaths on the "
                      "trail spikes ([trailbuf] killed)",
                      g_fwFileOnlyLines + kills, kills);
        g_fwFileOnlyLines = 0;
    }

    if (m_stateDiffRestores > 0) {
        log::info(
            "[fw][statediff] {} restores: {} identical, {} cached-only, "
            "{} real",
            m_stateDiffRestores,
            m_stateDiffRestores - m_stateDiffCachedOnly - m_stateDiffReal,
            m_stateDiffCachedOnly, m_stateDiffReal);
    }
    m_stateDiffRestores = 0;
    m_stateDiffCachedOnly = 0;
    m_stateDiffReal = 0;

    if (m_stepCount > 0) {
        double const ms = static_cast<double>(m_stepNanos) / 1'000'000.0;
        double const wallMs = std::chrono::duration<double, std::milli>(
                                  Clock::now() - m_runStart)
                                  .count();
        double const workMs =
            static_cast<double>(m_tickNanos) / 1'000'000.0;
        double const restoreMs =
            static_cast<double>(m_restoreNanos) / 1'000'000.0;

        log::info(
            "[fw][perf] wall={:.0f}ms work={:.0f}ms ({:.1f}% duty) "
            "step={:.0f}ms restore={:.0f}ms over {} restores, other={:.0f}ms",
            wallMs, workMs, wallMs > 0.0 ? workMs / wallMs * 100.0 : 0.0, ms,
            restoreMs, m_restoreCount,
            std::max(0.0, workMs - ms - restoreMs));

        log::info(
            "[fw][perf] {} ticks in {:.0f}ms stepping ({:.1f}us/tick, batch={})",
            m_stepCount, ms,
            static_cast<double>(m_stepNanos) / 1000.0 /
                static_cast<double>(m_stepCount),
            this->stepBatch());
    }
    m_stepNanos = 0;
    m_stepCount = 0;

    lstar::Solver::get()->markDirty();

    m_running = false;
    m_stageId = Stage::Idle;
    m_stage = "idle";
    this->resetDisplay();
    m_status = std::move(message);
    m_generation++;

    if (!ok) FWWARN("[FrameWindow] {}", m_status);

    if (m_trip.pending) {
        m_trip.pending = false;
        if (PlayLayer::get()) {
            this->beginTrip();
        } else {
            if (m_trip.record) bot->setMode(Bot::Mode::Recording);
            m_trip = {};
        }
    }
}

void FrameWindowAnalyzer::cancel() {
    if (!m_running) return;
    m_stoppedByPlayer = true;
    this->stopShort();
    this->finish("Canceled.", false);
}

void FrameWindowAnalyzer::tick(PlayLayer* pl) {
    if (m_trip.active) this->stepTrip(pl);
    if (pl) this->updateTripLabel(pl);
    if (!m_running) return;

#if GB_SAFETY_2209
    // GucciBot (2026-11-17): GD 2.2091's own Ignore Damage, once a drawn
    // frame while a run counts (gdIgnoreDamage). It stays on until it is
    // turned off, so a frame's look sees it for the ticks in between too.
    if (pl && !m_gdIgnoreDamageSeen && gucci::safemode::gdIgnoreDamageOn()) {
        m_gdIgnoreDamageSeen = true;
        m_gdIgnoreDamage = true;
        log::warn("[GucciBot] Calculate: GD's Ignore Damage is on during this run; its windows aren't legit");
    }
#endif

    ScopeTimer timer{m_tickNanos};

    if (!pl) {
        m_stoppedByPlayer = true;
        this->stopShort();
        this->finish("Left the level.", false);
        return;
    }

    if (pl->m_isPaused) return;

    auto bot = Bot::get();
    auto& updater = bot->updater();
    auto& pf = bot->practiceFix();

    auto const now = Clock::now();

    // GucciBot: the time cap (Calculate page, Speed). Past it the run stops
    // where it is, as Cancel would, but keeps and saves what it measured.
    if (int const cap = SLSettings::get()->frameWindow.timeCapMinutes;
        cap > 0 && now - m_runStart > std::chrono::minutes(cap)) {
        this->stopShort();
        if (m_mid.on) {  // GucciBot (2026-12-27): the middle path
            this->finish(fmt::format("Stopped at the {}-minute time cap, so there's no middle path. Raise the cap "
                                     "(Calculate page: Advanced, Show advanced settings, Speed).", cap),
                         false);
            return;
        }
        // GucciBot (2026-11-15): out of this run's inputs (a range or a
        // Continue measures only some), and Continue picks up from here.
        this->finish(fmt::format("Stopped at the {}-minute time cap with {} of {} inputs measured. Raise the "
                                 "cap (Calculate page: Advanced, Show advanced settings, Speed), or press Continue from where it "
                                 "stopped to "
                                 "measure the rest.",
                                 cap, m_measured, this->probeTotal()),
                     true);
        return;
    }

    int64_t budgetMs = std::max(1, m_budgetMs->inner());
    if (m_turbo->inner()) {
        budgetMs = std::clamp(m_turboBudgetMs->inner(), 1, 2000);
    } else if (m_adaptiveBudget->inner() && m_haveLastTickCall) {
        double const elapsedMs =
            std::chrono::duration<double, std::milli>(now - m_lastTickCall)
                .count();
        double const share =
            std::clamp(m_budgetSharePercent->inner(), 1, 90) / 100.0;
        int64_t const ceiling =
            std::max<int64_t>(budgetMs, std::max(1, m_maxBudgetMs->inner()));
        budgetMs = std::clamp<int64_t>(
            static_cast<int64_t>(elapsedMs * share), budgetMs, ceiling);
    }
    m_lastTickCall = now;
    m_haveLastTickCall = true;

    g_deadline = now + std::chrono::milliseconds(budgetMs);

    while (true) {
        if (Clock::now() >= g_deadline) return;

        if (m_restoreFailed) {
            this->finish("Checkpoint restore was bypassed. Stopping.", false);
            return;
        }

        switch (m_stageId) {
            case Stage::Capture: {
                m_noclip = m_captureNoclip;


                uint32_t const captureEnd =
                    m_samples.empty()
                        ? 0u
                        : m_samples.back().frame + 1u +
                              static_cast<uint32_t>(std::max(0, m_horizon));

                if (m_index >= m_samples.size() &&
                    updater.getFrame() >= captureEnd) {
                    this->applyOrbAwareSkip();

                    if (m_captureDeathFrame != UINT32_MAX) {
                        bool const hitchDuringSession =
                            updater.m_droppedTimeFrame != UINT32_MAX;
                        bool const confirmedBad =
                            hitchDuringSession || m_trailDiverged;

                        if (confirmedBad) {
                            size_t const before = m_samples.size();
                            std::erase_if(m_samples, [this](Sample const& s) {
                                return s.frame >= m_captureDeathFrame;
                            });
                            size_t const dropped = before - m_samples.size();
                            m_filtered += static_cast<int>(dropped);
                            if (dropped > 0)
                                FWWARN(
                                    "[fw][capture] dropping the {} input(s) "
                                    "recorded past frame {}: {}",
                                    dropped, m_captureDeathFrame,
                                    m_trailDiverged
                                        ? "capture left the recorded path"
                                        : "frame hitch skipped game time");
                        } else {
                            log::info(
                                "[fw][capture] died at frame {} and "
                                "continued on noclip, keeping {} later "
                                "sample(s)",
                                m_captureDeathFrame,
                                std::count_if(
                                    m_samples.begin(), m_samples.end(),
                                    [this](Sample const& s) {
                                        return s.frame >= m_captureDeathFrame;
                                    }));
                        }

                        if (hitchDuringSession)
                            FWWARN(
                                "[fw][capture] frame hitch skipped game time "
                                "at frame {}, re-record before trusting these "
                                "results",
                                updater.m_droppedTimeFrame);
                    }

                    if (m_samples.empty()) {
                        this->finish("No measurable inputs after filtering.",
                                     false);
                        return;
                    }
                    m_noclip = false;
                    m_total = m_samples.size();
                    m_index = 0;
                    m_stage = "probe";
                    m_status = "Probing";

                    FWLOG("[fw][capture] DONE at frame {}, {} inputs to probe",
                          updater.getFrame(), m_total);

                    this->detectSetupGroups();
                    // GucciBot (2026-11-15): which inputs a Continue measures,
                    // now that the samples are settled (and the setup groups
                    // known).
                    if (m_resume) this->buildResumeMask();

                    pf.clearStoredFrames();
                    pf.removeAll();
                    pl->resetLevel();
                    bot->replaySystem().onReset(0);
                    // Back at frame 0 without hardResetToStart: forget the trace too.
                    g_traceLastFrame = UINT32_MAX;
                    if (m_mid.on) {  // GucciBot (2026-12-27): the middle path
                        this->beginMiddle();
                        continue;
                    }

                    while (m_index < m_samples.size() &&
                           !this->inProbeRange(m_index))
                        m_index++;
                    if (m_index >= m_samples.size()) {
                        this->finish(m_resume ? "Every input left was filtered out (releases that can't matter), "
                                                "so there was nothing more to count."
                                              : "No input in that range.",
                                     false);
                        return;
                    }
                    m_probeStartIndex = m_index;
                    m_probeFirstDoneAt = {};
                    if (m_resume)
                        m_status = fmt::format("Probing (continued from click {})", m_resumeNumber);

                    this->beginClick();
                    m_stageId = Stage::Rewind;
                    continue;
                }


                uint32_t const last = captureEnd;
                auto const r = this->stepToward(pl, last);
                if (r == StepResult::OutOfBudget) return;
                if (r == StepResult::Died) {
                    uint32_t const deathFrame = updater.getFrame();
                    this->noteCaptureDeath(deathFrame);

                    if (!m_captureNoclip) {
                        m_captureNoclip = true;
                        m_captureDeathFrame = deathFrame;
                        m_noclip = true;
                        FWWARN(
                            "[fw][capture] DIED at frame {} after {}/{} "
                            "samples, continuing with noclip",
                            deathFrame, m_index, m_samples.size());
                    }
                    continue;
                }
                if (r == StepResult::Reached && m_index < m_samples.size()) {
                    FWLOG(
                        "[fw][capture] STALLED: reached target {} at frame {} "
                        "but only {}/{} samples captured (next at {})",
                        last, updater.getFrame(), m_index, m_samples.size(),
                        m_samples[m_index].frame);
                    this->finish(
                        fmt::format(
                            "Capture stopped at frame {} with {} of {} inputs "
                            "recorded.",
                            updater.getFrame(), m_index, m_samples.size()),
                        false);
                    return;
                }
                continue;
            }

            case Stage::Advance: {
                m_noclip = m_noclipNextAdvance;
                auto const r = this->stepToward(pl, m_branchFrame);
                m_noclip = false;
                if (r != StepResult::OutOfBudget) m_noclipNextAdvance = false;
                if (r == StepResult::OutOfBudget) return;
                if (r == StepResult::Reached && m_pathDiverged) {
                    if (!m_triedHardReset && !m_resyncGaveUp) {
                        m_triedHardReset = true;
                        FWWARN(
                            "[fw][click {}] advance to branch {} left the "
                            "captured path, replaying from frame 0",
                            m_index + 1, m_branchFrame);
                        this->hardResetToStart();
                        continue;
                    }
                    if (m_triedHardReset) {
                        m_resyncFailures++;
                        if (m_resyncFailures >= MAX_RESYNC_FAILURES &&
                            !m_resyncGaveUp) {
                            m_resyncGaveUp = true;
                            FWWARN(
                                "[fw][click {}] replay from frame 0 still "
                                "does not reproduce the capture, re-sync off "
                                "for the rest of this pass",
                                m_index + 1);
                        }
                    }
                }
                if (r == StepResult::Died) {
                    if (!m_triedHardReset) {
                        m_triedHardReset = true;
                        FWLOG(
                            "[fw][click {}] could not reach branch {} from "
                            "the checkpoint, replaying from frame 0",
                            m_index + 1, m_branchFrame);
                        this->hardResetToStart();
                        continue;
                    }
                    // GucciBot (2026-11-15): stopped here, at this input:
                    // the windows past it from before the run stay.
                    // Ended here once (not abortClick: its nextClick finished
                    // the run itself at the last input, and the second finish
                    // then wiped the stop point the first had set).
                    this->stopShort();
                    FWWARN("[fw][click {}] NOT MEASURED @ frame {}: {}", m_index + 1, m_recorded,
                           "died before reaching the branch point");
                    m_skipped++;
                    this->noteSkipped();
                    this->finish(
                        fmt::format("Measured {} of {} inputs. The macro "
                                    "cannot be replayed past frame {}.",
                                    m_measured, this->probeTotal(),
                                    updater.getFrame()),
                        true);
                    return;
                }
                if (m_triedHardReset && !m_pathDiverged) m_resyncFailures = 0;
                m_triedHardReset = false;
                FWLOG("[fw][click {}] advanced to branch {} (frame now {})",
                      m_index + 1, m_branchFrame, updater.getFrame());
                m_stageId = Stage::Snapshot;
                continue;
            }

            case Stage::Rewind: {
                if (m_haveCheckpoint) {
                    if (!this->restoreToBranch()) continue;
                }

                if (updater.getFrame() > m_branchFrame) {
                    FWLOG(
                        "[fw][click {}] branch {} behind current frame {}, "
                        "replaying from frame 0",
                        m_index + 1, m_branchFrame, updater.getFrame());
                    this->hardResetToStart();
                }

                m_stageId = Stage::Advance;
                continue;
            }

            case Stage::Snapshot: {
                this->releaseCheckpoint();

                logPlayerState("at-snapshot", pl->m_player1);

                m_cpObject = pl->createCheckpoint();
                if (!m_cpObject) {
                    this->finish("Could not create a checkpoint.", false);
                    return;
                }
                m_cpObject->retain();
                // Upstream passes m_frameOnLastAttempt here because Silicate's
                // SavedCheckpoint carries TWO frame fields: m_attemptStartFrame
                // (this argument) and m_frame, which it fills itself from
                // getFrame(). GucciBot's SavedCheckpointState has only one,
                // m_frameOffset, and fills it FROM this argument -- and that
                // single field is what the restore path feeds back into
                // m_frameOnLastAttempt. Passing the attempt start therefore
                // restored every leg to frame 0: right position, wrong clock,
                // so each leg died within ~18 frames and every window measured
                // 0 with "IMPOSSIBLE". Pass the frame the snapshot is actually
                // taken at, which is what GucciBot's field means.
                m_saved = pf.createCheckpoint(m_cpObject, updater.getFrame());
                m_haveCheckpoint = true;
                this->captureStateBytes(pl);

                FWLOG(
                    "[fw][click {}] snapshot at frame {} (checkpoint frame {}, "
                    "attemptStart {})",
                    m_index + 1, updater.getFrame(), m_saved.m_frameOffset,
                    updater.m_frameOnLastAttempt);

                while (m_setupGroupCursor < m_setupGroups.size() &&
                       m_setupGroups[m_setupGroupCursor].first < m_index)
                    m_setupGroupCursor++;

                if (m_setupGroupCursor < m_setupGroups.size() &&
                    m_setupGroups[m_setupGroupCursor].first == m_index) {
                    this->beginSetupGroup(m_setupGroups[m_setupGroupCursor]);
                    m_stageId = Stage::ResolveSetup;
                    continue;
                }

                this->beginShift(0);
                continue;
            }

            case Stage::ResolveSetup: {
                auto const& sg = m_setupGroups[m_setupGroupCursor];

                if (m_setupLegActive) {
                    auto const r = this->stepToward(pl, m_setupLegTarget);
                    if (r == StepResult::OutOfBudget) return;
                    bool const survived = r != StepResult::Died;
                    m_setupLegActive = false;
                    this->checkLegDispatch();  // GucciBot (2026-10-23): the 2-player fixes
                    this->closeTrailLeg(survived);  // GucciBot (2026-10-23): the Leg Trail

                    if (survived)
                        m_setupSurvivors.emplace_back(m_setupLeaderShift,
                                                      m_setupCombo);

                    if (!this->advanceSetupCombo(sg)) {
                        this->endSetupGroup(sg);
                        m_setupGroupCursor++;
                        this->beginClick();
                        m_stageId = Stage::Rewind;
                    }
                    continue;
                }

                this->beginSetupLeg(sg);
                continue;
            }

            case Stage::Probe:
            case Stage::Recover: {
                if (!m_testActive) {
                    m_stageId = Stage::Rewind;
                    continue;
                }

                auto const r = this->stepToward(pl, m_testTarget);
                if (r == StepResult::OutOfBudget) return;

                this->checkLegDispatch();  // GucciBot (2026-10-23): the 2-player fixes
                this->closeTrailLeg(r != StepResult::Died);  // GucciBot (2026-10-23): the Leg Trail
                this->concludeShift(r != StepResult::Died);
                continue;
            }

            case Stage::Dependent: {
                if (!this->stepDependent(pl)) return;
                continue;
            }

            case Stage::Suggest: {
                if (!this->stepSuggest(pl)) return;
                continue;
            }

            case Stage::Middle: {
                if (!this->stepMiddle(pl)) return;
                continue;
            }

            case Stage::Finish:
            case Stage::Idle:
            default:
                return;
        }
    }
}

size_t FrameWindowAnalyzer::resultFor(size_t sample) const {
    auto const& s = m_samples[sample];
    for (size_t i = 0; i < m_results.size(); i++) {
        auto const& mk = m_results[i];
        if (mk.frame == s.frame && mk.player2 == s.player2 &&
            mk.release == s.release)
            return i;
    }
    return NO_INDEX;
}

void FrameWindowAnalyzer::resetActions() {
    auto& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    if (actions.size() != m_originalFrames.size()) return;
    for (size_t k = 0; k < actions.size(); k++) {
        actions[k].m_frame = m_originalFrames[k];
        scbf::setOffset(actions[k], m_originalOffsets[k]);
    }
    this->syncDispatch();  // GucciBot (2026-10-23): the 2-player fixes
}

void FrameWindowAnalyzer::placeAt(size_t k, double pos) {
    auto& action = Bot::get()->replaySystem().m_actionAtom.m_actions[k];
    double const whole = std::max(0.0, std::floor(pos));
    action.m_frame = static_cast<uint64_t>(whole);
    scbf::setOffset(action, pos > whole ? pos - whole : 0.0);
    this->followPartner(k);  // GucciBot (2026-10-23): the 2-player fixes
}

// ---- The dependent pass ------------------------------------------------------
//
// anticroom's, from the 2026-09-26 "slc count" drop: an input whose window
// depends on where the input before it landed is measured again with that
// input moved across its own window, and its window becomes the average,
// shown as ~N. Reworked 2026-10-23 after the antics-counter beta.6 changelog
// ("Dependent Pair Search improved: a lot faster and more accurate"). We have
// the changelog, not the source, so the rework is ours, aimed at what was
// wrong with our copy: it scanned the input across the whole search distance
// at an eighth of a tick, at seven alignments, for nearly every input
// (hundreds of test runs each); it measured whole-frame windows in sub-tick
// slots; it moved the input alone, without its release; and zero-width
// alignments pulled the average down.
//
// Now, for a tight input whose input before it is within the search distance
// (beginDependentPass):
// - The input before goes to the edges of its own window, and for a window
//   Calculate counted sub-tick, halfway to each edge too. At its own timing
//   the input's window is Calculate's count, so that isn't measured again.
// - The input is measured in its own units (whole frames, or CBF slots for a
//   window counted sub-tick) and moved the way its own count moved it: a whole
//   frame with the rest of its player's inputs (Retime), and when that dies,
//   with only its release (Buffer), and with Recovery Range, when that dies
//   too, with the input after it moved up to the recovery window either way
//   (beginRecovery); a sub-tick shift with its release. Each test runs as far
//   as the count's own do (legReach).
// - Its window is searched from its own: the two edges, then the same moved
//   along with the input before, then inside each, then a short scan nearest
//   its own timing. Its window there is the unbroken run around the timing
//   nearest its own that survived (its own timing is tried first when it
//   lies between two that survived). Each edge is tested one unit past it
//   first, then walked a unit at a time through every unit (as the count
//   walks them), or for slots with Bisect edges on galloped out and bisected
//   back (as the count's sub-tick pass bisects, taking the window as whole
//   between the timings it tested).
// - The pair is independent when the input survives at every alignment and
//   its window there is within a frame of its own count; nothing changes then.
//   Otherwise ~N is the average over the alignments where it can still be hit,
//   Calculate's count among them, and the share of them is kept with it.

bool FrameWindowAnalyzer::beginDependentPass(std::string message) {
    m_depRes = 1;
    if (m_subframeProbe->inner()) {
        double const hz = static_cast<double>(
            std::clamp<int64_t>(m_cbfInputHz->inner(), 240, MAX_CBF_HZ));
        m_depRes = std::clamp<int64_t>(
            std::llround(hz / std::max(1.0, m_baseTps)), 1,
            MAX_RESOLVABLE_SLOTS);
    }

    // GucciBot (2026-10-23): only the pairs that can matter, from anticroom's
    // antics-counter beta.6 changelog ("Dependent Pair Search improved: a lot
    // faster and more accurate"; the changelog, no source). It took every
    // input whose input before was within the Horizon, which is nearly every
    // input, at hundreds of test runs each. Now: a tight input (its window at
    // most the Tight threshold), whose input before is within the search
    // distance of it, so close enough to pin it.
    int const tight = std::max(0, m_tightThreshold->inner());

    m_depPairs.clear();
    for (size_t a = 0; a < m_samples.size(); a++) {
        size_t const b = this->nextSampleFor(a);
        if (b == NO_INDEX) continue;
        if (!this->inProbeRange(b)) continue;
        if (m_samples[b].frame - m_samples[a].frame >
            static_cast<uint32_t>(m_sweep))
            continue;

        size_t const ra = this->resultFor(a);
        size_t const rb = this->resultFor(b);
        if (ra == NO_INDEX || rb == NO_INDEX) continue;

        auto const& ma = m_results[ra];
        auto const& mb = m_results[rb];
        if (ma.desynced || mb.desynced || mb.hidden || mb.unbounded) continue;
        if (ma.window <= 0 || mb.window <= 0) continue;
        // GucciBot (2026-10-23): no pair with a wide mark (Max Window) in it.
        // Its low..high is where its count stopped, one side only, so the
        // input before would be moved across half its band, and a wide click
        // is a lenient one.
        if (ma.wide || mb.wide) continue;
        if (mb.window > tight) continue;

        // GucciBot (2026-10-23): each in its own units, whole frames or, for
        // a window Calculate counted sub-tick, CBF slots. A whole-frame
        // window used to be searched in slots whenever sub-tick counting was
        // on, so its ~N wasn't in the unit of its own count.
        DependentPair pair;
        pair.a = a;
        pair.b = b;
        pair.markB = rb;
        pair.resA = ma.cbf ? m_depRes : 1;
        pair.resB = mb.cbf ? m_depRes : 1;
        // GucciBot (2026-11-10): a steered input before it moves across its
        // plain band; this pass never steers.
        pair.aLo = static_cast<double>(ma.havePlain ? ma.plainLow : ma.low) / static_cast<double>(pair.resA);
        pair.aHi = static_cast<double>(ma.havePlain ? ma.plainHigh : ma.high) / static_cast<double>(pair.resA);
        if (pair.aHi <= pair.aLo) continue;
        pair.strictLo = mb.low;
        pair.strictHi = mb.high;
        if (pair.strictHi < pair.strictLo) continue;

        size_t const aiA = m_samples[a].actionIndex;
        // Not when the input before is still held as this one comes (two
        // buttons of one player, in a platformer): its release, which moves
        // with it, would land among this one's.
        if (size_t const relA = this->pairedReleaseFor(aiA);
            relA != NO_INDEX && relA > m_samples[b].actionIndex)
            continue;
        double const earliest = static_cast<double>(m_originalFrames[aiA]) +
                                m_originalOffsets[aiA] +
                                std::min(pair.aLo, 0.0);
        pair.base = static_cast<uint32_t>(
            std::max(0.0, std::floor(earliest) - 1.0));

        m_depPairs.push_back(pair);
    }

    if (m_depPairs.empty()) {
        FWLOG("[fw][dependent] no tight input with the input before it within "
              "{} frames to check",
              m_sweep);
        return false;
    }

    // GucciBot (2026-10-23): in checkpoint order, so each pair's checkpoint
    // is reached by playing on from the last one. In input order a pair whose
    // input before can go earlier than the last pair's (and in a 2-player
    // macro, any pair after the other player's) replayed from frame 0.
    std::stable_sort(m_depPairs.begin(), m_depPairs.end(),
                     [](DependentPair const& x, DependentPair const& y) {
                         return x.base < y.base;
                     });

    {
        auto const line = fmt::format(
            "[fw][dependent] checking {} pair(s): tight inputs (window {} or "
            "less) with the input before within {} frames; sub-tick windows in "
            "{} slot(s) a frame",
            m_depPairs.size(), tight, m_sweep, m_depRes);
        log::info("{}", line);
        fwFileLog(line);
    }

    m_depFinishMessage = std::move(message);
    m_depCursor = 0;
    m_depBaseReady = false;
    m_depAdvancing = false;
    m_depLegActive = false;
    m_depRetry = false;
    m_depLegs = 0;
    m_depIndependent = 0;
    m_depFlagged = 0;
    m_depSkipped = 0;
    m_depPassStart = Clock::now();
    m_phase = Phase::Later;
    m_shift = 0;
    m_stageId = Stage::Dependent;
    m_stage = "dependent";
    m_status = "Checking dependent pairs";
    m_index = m_samples.size() - 1;
    return true;
}

bool FrameWindowAnalyzer::stepDependent(PlayLayer* pl) {
    auto bot = Bot::get();
    auto& updater = bot->updater();
    auto& pf = bot->practiceFix();

    if (m_depCursor >= m_depPairs.size()) {
        this->resetActions();
        cbf::Engine::get()->reset();
        // GucciBot (2026-10-23): what the pass found and what it cost, in the
        // file whether or not Verbose log is on.
        {
            double const secs =
                std::chrono::duration<double>(Clock::now() - m_depPassStart)
                    .count();
            auto const line = fmt::format(
                "[fw][dependent] done: {} pair(s) in {:.1f} s and {} test "
                "runs: {} independent, {} shown as ~N, {} skipped",
                m_depPairs.size(), secs, m_depLegs, m_depIndependent,
                m_depFlagged, m_depSkipped);
            log::info("{}", line);
            fwFileLog(line);
        }
        // GucciBot: Juice's count for the suspicious clicks comes after.
        if (this->beginSuggestPass(m_depFinishMessage))
            return true;
        this->finish(std::move(m_depFinishMessage), true);
        return true;
    }

    auto const& pair = m_depPairs[m_depCursor];

    if (!m_depBaseReady) {
        uint32_t const base = pair.base;

        if (!m_depAdvancing) {
            // GucciBot (2026-10-23): the 2-player fixes in a 1-player level.
            // An import that writes a tick's clicks one flag at a time can
            // store the other half of the input before (pairDualClicks), or of
            // its release, after this input. placeAt keeps a pair's halves
            // together, so a Retime leg, which moves everything from this input
            // on, took the input before (or its release) along with that half,
            // off its alignment, while its room still counted on the alignment.
            // Left where it is, the half plays out of order. Either way the
            // input before can't move without this input moving the same, so
            // the pair is skipped. Never true without pairs.
            size_t const aiA = m_samples[pair.a].actionIndex;
            size_t const aiB = m_samples[pair.b].actionIndex;
            size_t const relA = this->pairedReleaseFor(aiA);
            auto const halfAfter = [&](size_t k) {
                size_t const half = this->partnerOf(k);
                return half != NO_INDEX && half > aiB;
            };
            if (halfAfter(aiA) ||
                (relA != NO_INDEX && relA != aiB && halfAfter(relA))) {
                FWWARN("[fw][dependent] click {}: click {} or its release is "
                       "stored under both players' flags with its other half "
                       "after this click, so it can't move without this one, "
                       "skipping it",
                       pair.b + 1, pair.a + 1);
                m_depSkipped++;
                m_depCursor++;
                return true;
            }

            m_depPairStart = Clock::now();
            m_depPairLegs = 0;
            m_status = fmt::format("Checking dependent pairs: {} of {}",
                                   m_depCursor + 1, m_depPairs.size());
            cbf::Engine::get()->reset();
            this->resetActions();
            if (m_haveCheckpoint && m_saved.m_frameOffset <= base) {
                if (!this->restoreToBranch()) return true;
            } else {
                // GucciBot (2026-10-23): said, so a run's log shows the pairs
                // going in checkpoint order: only the first should need it.
                FWLOG("[fw][dependent] click {}: replaying from frame 0 to "
                      "reach frame {}",
                      pair.b + 1, base);
                this->hardResetToStart();
            }
            m_depAdvancing = true;
        }

        m_noclip = m_noclipNextAdvance;
        auto const r = this->stepToward(pl, base);
        m_noclip = false;
        if (r == StepResult::OutOfBudget) return false;
        m_noclipNextAdvance = false;
        m_depAdvancing = false;

        if (r == StepResult::Died) {
            FWWARN("[fw][dependent] could not reach frame {} for click {}, "
                      "skipping it",
                      base, pair.b + 1);
            m_depSkipped++;
            m_depCursor++;
            return true;
        }

        this->releaseCheckpoint();
        m_cpObject = pl->createCheckpoint();
        if (!m_cpObject) {
            this->finish("Could not create a checkpoint.", false);
            return true;
        }
        m_cpObject->retain();
        // GucciBot: our createCheckpoint takes the checkpoint's own frame
        // (Silicate's takes the attempt's start and reads the frame itself).
        // Passing the attempt's start here had every restore to this
        // checkpoint fail the frame check in restoreToBranch, and Calculate
        // stop with "Checkpoint restore was bypassed" in the dependent pass
        // (docs/CALC_PORT_AUDIT.md). The capture's checkpoint in tick() was
        // ported this way already.
        m_saved = pf.createCheckpoint(m_cpObject, updater.getFrame());
        m_haveCheckpoint = true;

        // GucciBot (2026-10-23): where the input before goes: the edges of
        // its own window, and for one counted sub-tick halfway to each edge
        // too, on its own grid. Not its own timing: there the input's window
        // is Calculate's count.
        double const resA = static_cast<double>(pair.resA);
        std::vector<double> at{pair.aLo, pair.aHi};
        if (pair.resA > 1) {
            at.push_back(std::round(pair.aLo * 0.5 * resA) / resA);
            at.push_back(std::round(pair.aHi * 0.5 * resA) / resA);
        }
        // An alignment that would take the input before, or its release,
        // past another input of its player that stays put is left out: in
        // its own count Retime moved those along, here they stay, and inputs
        // out of order stall the replay.
        size_t const aiA = m_samples[pair.a].actionIndex;
        size_t const aiB = m_samples[pair.b].actionIndex;
        size_t const relA = this->pairedReleaseFor(aiA);
        auto const& actions = bot->replaySystem().m_actionAtom.m_actions;
        // GucciBot (2026-10-23): the 2-player fixes in a 1-player level. With
        // pairs (pairDualClicks) the two flags are one stream of clicks there,
        // played in the macro's own order, and placeAt moves the other halves
        // of the input before and of its release with them. So every input
        // between them, under either flag, keeps its order too, those halves
        // moved with them: an import that writes a tick's clicks one flag at
        // a time puts the other half of an earlier release among them, and
        // passing it stalled every leg at that alignment. Without pairs,
        // partnerOf is NO_INDEX and only its player's inputs count, as before.
        bool const eitherFlag = !m_partner.empty();
        size_t const halfA = this->partnerOf(aiA);
        size_t const halfRel = this->partnerOf(relA);
        auto const keepsOrder = [&](double p) {
            double last = -1.0;
            for (size_t k = aiA; k < aiB; k++) {
                if (!isMeasurableInput(actions[k]) ||
                    (!eitherFlag &&
                     actions[k].m_player2 != actions[aiA].m_player2))
                    continue;
                double pos = static_cast<double>(m_originalFrames[k]) +
                             m_originalOffsets[k];
                if (k == aiA || k == relA || k == halfA || k == halfRel)
                    pos += p;
                double const frame = std::floor(pos);
                if (frame < last) return false;
                last = frame;
            }
            return true;
        };
        m_depPoints.clear();
        for (double p : at) {
            bool const seen = std::any_of(
                m_depPoints.begin(), m_depPoints.end(),
                [p](double q) { return std::abs(q - p) < 1e-9; });
            if (std::abs(p) < 1e-9 || seen) continue;
            if (!keepsOrder(p)) {
                FWLOG("[fw][dependent] click {}: click {} at {:+g} would pass "
                      "another of its player's inputs, left out",
                      pair.b + 1, pair.a + 1, p);
                continue;
            }
            m_depPoints.push_back(p);
        }

        m_depDone.clear();
        m_depPoint = 0;
        m_index = pair.b;
        if (m_depPoints.empty()) {
            FWWARN("[fw][dependent] click {}: click {} can't move without "
                   "passing another of its player's inputs, skipping it",
                   pair.b + 1, pair.a + 1);
            m_depSkipped++;
            m_depCursor++;
            return true;
        }
        m_depBaseReady = true;
        this->startDependentPoint();
        return true;
    }

    if (!m_depLegActive) {
        int64_t shift = 0;
        ShiftMode mode = ShiftMode::Buffer;
        int recovery = 0;
        if (this->nextDependentShift(shift, mode, recovery)) {
            this->launchDependentLeg(shift, mode, recovery);
            return true;
        }

        this->finishDependentPoint();
        if (++m_depPoint >= m_depPoints.size()) {
            this->finishDependentPair();
            return true;
        }
        this->startDependentPoint();
        return true;
    }

    auto const r = this->stepToward(pl, m_depLegTarget);
    if (r == StepResult::OutOfBudget) return false;
    m_depLegActive = false;
    this->checkLegDispatch();  // GucciBot (2026-10-23): the 2-player fixes
    this->closeTrailLeg(r != StepResult::Died);  // GucciBot (2026-10-23): the Leg Trail
    this->recordDependentLeg(r != StepResult::Died);
    return true;
}

// GucciBot (2026-10-23): where action k sits at this alignment before the
// input under test is moved: the input before and its release moved to it,
// the rest where the macro has them.
double FrameWindowAnalyzer::depPlaced(size_t k) const {
    auto const& pair = m_depPairs[m_depCursor];
    size_t const aiA = m_samples[pair.a].actionIndex;
    size_t const aiB = m_samples[pair.b].actionIndex;
    size_t const relA = this->pairedReleaseFor(aiA);
    auto const aligned = [&](size_t j) {
        return j == aiA || (j != aiB && j == relA);
    };
    // GucciBot (2026-10-23): the 2-player fixes. The other halves of their
    // pairs (pairDualClicks) too: placeAt takes them along. NO_INDEX
    // without pairs, so nothing changes then.
    size_t const half = this->partnerOf(k);
    double pos =
        static_cast<double>(m_originalFrames[k]) + m_originalOffsets[k];
    if (aligned(k) || (half != NO_INDEX && aligned(half)))
        pos += m_depPoints[m_depPoint];
    return pos;
}

// GucciBot (2026-10-23): whether a Buffer test (the input and its release
// moved, the rest left) may use this shift at this alignment: the room
// startDependentPoint worked out, by bufferShiftValid's rule, with its
// release kept after any input of its player inside its hold, and the other
// half of its pair (the 2-player fixes) kept among its own flag's the same
// way.
bool FrameWindowAnalyzer::depBufferValid(int64_t shift) const {
    return shift >= m_depBufLo && shift <= m_depBufHi;
}

// GucciBot (2026-10-23): with Recovery Range, the first offset from `from`
// on, within the recovery window, by which a recovery leg of this
// whole-frame shift may move the input after it: not 0 (the leg that just
// died, played again), and not one that puts it or its release on or past
// the action beside it. beginRecovery's rule, on the actions where this
// alignment and a Retime leg of this shift put them. Past the window when
// there is none, or no input after it to move.
int FrameWindowAnalyzer::nextDepRecovery(int64_t shift, int from) const {
    auto const& pair = m_depPairs[m_depCursor];
    size_t const nb = this->nextSampleFor(pair.b);
    if (nb == NO_INDEX) return m_recovery + 1;

    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    size_t const aiB = m_samples[pair.b].actionIndex;
    bool const p2 = m_samples[pair.b].player2;
    size_t const ni = m_samples[nb].actionIndex;
    size_t const niRel = this->pairedReleaseFor(ni);
    double const moved =
        static_cast<double>(shift) / static_cast<double>(pair.resB);
    // GucciBot (2026-10-23): the 2-player fixes, as in beginRecovery. A Retime
    // leg moves the count's Retime tail (inRetimeTail), and placeAt takes the
    // other half of a pair (pairDualClicks) wherever its input goes, so a
    // half whose input is in the tail is moved with it too. Without pairs,
    // the input and the rest of its player's inputs, as before.
    auto const frameOf = [&](size_t k) {
        size_t const half = this->partnerOf(k);
        bool const retimed =
            this->inRetimeTail(k, aiB, p2) ||
            (half != NO_INDEX && this->inRetimeTail(half, aiB, p2));
        double const pos =
            retimed ? static_cast<double>(m_originalFrames[k]) +
                          m_originalOffsets[k] + moved
                    : this->depPlaced(k);
        return static_cast<int64_t>(std::max(0.0, std::floor(pos)));
    };
    // GucciBot (2026-10-23): the 2-player fixes, as in beginRecovery. In a
    // 2-player level the action beside it is the player's own (movesWith):
    // the replay plays the other player's at their frames whatever this does
    // to the macro's order (syncDispatch). And the other halves of the next
    // input's pair and of its release's move with them. Neither without the
    // 2-player fixes.
    bool const ownOnly = this->countsByPlayer();
    size_t const niPair = this->partnerOf(ni);
    size_t const niRelPair = this->partnerOf(niRel);
    auto const movesHere = [&](size_t k) {
        return k == ni || k == niRel || k == niPair || k == niRelPair;
    };
    auto const fits = [&](size_t m, int o) {
        int64_t const at = frameOf(m) + o;
        if (at < 0) return false;
        for (size_t k = m; k-- > 0;) {
            if (movesHere(k)) continue;
            if (ownOnly && !this->movesWith(k, p2)) continue;
            if (at <= frameOf(k)) return false;
            break;
        }
        for (size_t k = m + 1; k < actions.size(); k++) {
            if (movesHere(k)) continue;
            if (ownOnly && !this->movesWith(k, p2)) continue;
            if (at >= frameOf(k)) return false;
            break;
        }
        return true;
    };
    // GucciBot (2026-10-23): and the other halves, as beginRecovery checks
    // them. NO_INDEX without pairs.
    int o = from;
    while (o <= m_recovery &&
           (o == 0 || !fits(ni, o) || (niRel != NO_INDEX && !fits(niRel, o)) ||
            (niPair != NO_INDEX && !fits(niPair, o)) ||
            (niRelPair != NO_INDEX && !fits(niRelPair, o))))
        o++;
    return o;
}

void FrameWindowAnalyzer::startDependentPoint() {
    auto const& pair = m_depPairs[m_depCursor];
    size_t const aiB = m_samples[pair.b].actionIndex;
    bool const p2 = m_samples[pair.b].player2;
    double const res = static_cast<double>(pair.resB);
    auto const origin = [this](size_t k) {
        return static_cast<double>(m_originalFrames[k]) + m_originalOffsets[k];
    };
    double const bPos = origin(aiB);

    m_depTested.clear();
    m_depQueue.clear();
    m_depQueueAt = 0;
    m_depQueueGroup = -1;
    m_depFound = false;
    m_depSurvivor = 0;
    m_depAnchored = false;
    m_depProbe = DepProbe::Find;
    m_depLowStep = 1;
    m_depHighStep = 1;
    m_depLowDone = false;
    m_depHighDone = false;
    m_depLowEdge = 0;
    m_depHighEdge = 0;
    m_depLowClipped = false;
    m_depHighClipped = false;
    m_depRetry = false;
    m_depRetryRecovery = 0;
    m_depLegRecovery = 0;
    m_depPointLegs = 0;

    // The frame a shift puts something at `pos` on, as placeAt puts it; the
    // least shift that puts it on frame f or later; the most that keeps it
    // before frame f. (Worked out, then checked against frameAt: a position
    // plus slots doesn't always land on a whole frame exactly in floating
    // point.)
    auto const frameAt = [res](double pos, int64_t s) {
        return std::floor(pos + static_cast<double>(s) / res);
    };
    auto const firstOnOrAfter = [&](double pos, double f) {
        auto s = static_cast<int64_t>(std::ceil((f - pos) * res));
        while (frameAt(pos, s) < f) s++;
        while (frameAt(pos, s - 1) >= f) s--;
        return s;
    };
    auto const lastBefore = [&](double pos, double f) {
        return firstOnOrAfter(pos, f) - 1;
    };

    // Its room, as Calculate's own count gives it: within the search
    // distance, not before the level, and on a later frame than the input
    // before it of its player (here, where this alignment put that one).
    // GucciBot (2026-10-23): but, as in the count, an input this alignment
    // leaves where the macro has it never keeps it from its own timing. The
    // macro can have two of its player's inputs on one frame (a platformer's
    // two buttons), and the count still tries its own timing then, only not
    // earlier; here that input's frame kept it out, and at every alignment.
    int64_t const reach = static_cast<int64_t>(m_sweep) * pair.resB;
    m_depLo = std::max(-reach, firstOnOrAfter(bPos, 0.0));
    if (size_t const prev = this->prevActionFor(aiB, p2); prev != NO_INDEX) {
        int64_t later =
            firstOnOrAfter(bPos, std::floor(this->depPlaced(prev)) + 1.0);
        size_t const aiA = m_samples[pair.a].actionIndex;
        if (prev != aiA && prev != this->pairedReleaseFor(aiA))
            later = std::min<int64_t>(later, 0);
        m_depLo = std::max(m_depLo, later);
    }
    m_depHi = reach;

    // What a Buffer test leaves where it is: the input stays before its
    // player's next input, and its release before the input after that.
    size_t const next = this->nextActionFor(aiB, p2);
    size_t const rel = this->pairedReleaseFor(aiB);
    int64_t pressRoom = reach;
    if (next != NO_INDEX)
        pressRoom = lastBefore(bPos, std::floor(this->depPlaced(next)));
    int64_t releaseRoom = reach;
    if (rel != NO_INDEX)
        if (size_t const after = this->nextActionFor(rel, p2); after != NO_INDEX)
            releaseRoom =
                lastBefore(origin(rel), std::floor(this->depPlaced(after)));
    // GucciBot (2026-10-23): another of its player's inputs inside its hold
    // (a platformer's other button) stays where it is while a Buffer test
    // moves the input and its release: the input may go no later than that
    // one's frame, and its release no earlier than the frame of the last one
    // before it. Playback fires a frame's actions in their order, so on the
    // same frame is fine and past it stalls the replay (the input waits for a
    // frame that has gone by, and nothing after it plays). Both bounds keep
    // the input's own timing in, as the macro has it.
    int64_t holdHi = reach;
    int64_t holdLo = -reach;
    if (rel != NO_INDEX && next != rel) {
        holdHi = lastBefore(bPos, std::floor(this->depPlaced(next)) + 1.0);
        if (size_t const inside = this->prevActionFor(rel, p2);
            inside != NO_INDEX && inside != aiB)
            holdLo = firstOnOrAfter(origin(rel),
                                    std::floor(this->depPlaced(inside)));
    }
    // GucciBot (2026-10-23): the 2-player fixes in a 1-player level. The
    // other half of its pair (pairDualClicks), which a Buffer test moves with
    // it (placeAt), keeps the same room among the inputs of its own flag:
    // after the one before it, before the one after it, its release before
    // the input after that, and in order with one inside its hold. The
    // count's Buffer try checks it the same way (bufferShiftValid). A 1-player
    // level plays the macro in its own order, so a half moved past one of
    // them stalled the replay. The other half shares its frame and its
    // release's, so its room is worked out from the same positions. Without
    // pairs these stay as wide as the search distance and change nothing.
    int64_t halfLo = -reach;     // the least shift, for either kind of test
    int64_t halfBufHi = reach;   // the most, for a whole-frame Buffer try
    int64_t halfSubHi = reach;   // the most, for a sub-tick shift
    if (size_t const half = this->partnerOf(aiB); half != NO_INDEX) {
        bool const hp2 =
            Bot::get()->replaySystem().m_actionAtom.m_actions[half].m_player2;
        if (size_t const prev = this->prevActionFor(half, hp2);
            prev != NO_INDEX) {
            halfLo = firstOnOrAfter(bPos,
                                    std::floor(this->depPlaced(prev)) + 1.0);
            // Unless this alignment moved it (the other half of the input
            // before or of its release), it never keeps it from its own
            // timing, as above.
            size_t const aiA = m_samples[pair.a].actionIndex;
            size_t const relA = this->pairedReleaseFor(aiA);
            size_t const its = this->partnerOf(prev);
            if (its == NO_INDEX || (its != aiA && its != relA))
                halfLo = std::min<int64_t>(halfLo, 0);
        }
        size_t const hNext = this->nextActionFor(half, hp2);
        size_t const hRel = this->pairedReleaseFor(half);
        int64_t hPress = reach;
        if (hNext != NO_INDEX)
            hPress = lastBefore(bPos, std::floor(this->depPlaced(hNext)));
        int64_t hRelease = reach;
        if (hRel != NO_INDEX)
            if (size_t const after = this->nextActionFor(hRel, hp2);
                after != NO_INDEX)
                hRelease = lastBefore(origin(hRel),
                                      std::floor(this->depPlaced(after)));
        int64_t hHoldHi = reach;
        if (hRel != NO_INDEX && hNext != hRel) {
            hHoldHi =
                lastBefore(bPos, std::floor(this->depPlaced(hNext)) + 1.0);
            if (size_t const inside = this->prevActionFor(hRel, hp2);
                inside != NO_INDEX && inside != half)
                halfLo = std::max(
                    halfLo, firstOnOrAfter(origin(hRel),
                                           std::floor(this->depPlaced(inside))));
        }
        halfBufHi = std::min(hPress, hRelease);
        halfSubHi = std::min(
            std::max<int64_t>(hRel != NO_INDEX ? hRelease : hPress, 0), hHoldHi);
    }
    // GucciBot (2026-10-23): and when an action this test leaves where it is
    // sits between the two halves of the input, or of its release, in the
    // macro (an import that writes a tick's clicks one flag at a time: P1
    // release, P1 press, P2 release, P2 press), the halves keep their frame.
    // They share that action's frame, and moved off it one half passes it
    // whichever way they go. A shift within the frame (sub-tick) passes
    // nothing. bufferShiftValid has the same rule for the count's Buffer try.
    // Without pairs these stay as wide as the search distance.
    int64_t keepLo = -reach;
    int64_t keepHi = reach;
    bool kept = false;
    {
        size_t const halfB = this->partnerOf(aiB);
        size_t const halfRel = this->partnerOf(rel);
        auto const moves = [&](size_t k) {
            return k == aiB || k == rel || k == halfB || k == halfRel;
        };
        for (size_t const x : {aiB, rel}) {
            size_t const other = this->partnerOf(x);
            if (other == NO_INDEX) continue;
            bool between = false;
            for (size_t k = std::min(x, other) + 1;
                 k < std::max(x, other) && !between; k++)
                between = !moves(k);
            if (!between) continue;
            kept = true;
            double const at = origin(x);
            keepLo = std::max(keepLo, firstOnOrAfter(at, std::floor(at)));
            keepHi = std::min(keepHi, lastBefore(at, std::floor(at) + 1.0));
        }
    }
    if (pair.resB > 1) {
        // A sub-tick shift moves it with its release only, as the count's
        // sub-tick pass does. (That pass only warns when one crosses the
        // next input; this keeps short of it, so no test plays its player's
        // inputs out of order and stalls the replay.) GucciBot (2026-10-23):
        // those inputs come after it, so no alignment moves them: like the
        // one before it above, they never keep it from its own timing.
        m_depHi = std::min(
            {m_depHi,
             std::max<int64_t>(rel != NO_INDEX ? releaseRoom : pressRoom, 0),
             holdHi, halfSubHi, keepHi});
        m_depLo = std::max({m_depLo, holdLo, halfLo, keepLo});
        // The count's own sub-tick legs don't keep to the halves' frame (they
        // only warn when one crosses an input), so a window measured inside
        // it can't be set against the count's: no room, at any alignment, and
        // the pair keeps its own count (left out, as 'no room').
        if (kept) m_depHi = m_depLo - 1;
        m_depBufLo = m_depLo;
        m_depBufHi = m_depHi;
    } else {
        // bufferShiftValid's rule as it reads, for the Buffer try of a
        // whole-frame shift that died retimed, and its release kept after
        // an input inside its hold, as above.
        m_depBufLo = std::max({m_depLo, holdLo, halfLo, keepLo});
        m_depBufHi =
            std::min({reach, pressRoom, releaseRoom, halfBufHi, keepHi});
    }

    if (m_depLo > m_depHi) return;

    // Where to look for a timing of it that survives, in groups tried whole,
    // so when one of a group survives, both of the window's edges it gave
    // are known: (0) its own window's edges; (1) the same moved along with
    // the input before (in that input's own count, a whole-frame shift of it
    // retimed this one with it, and survived); (2) inside its own window and
    // (3) inside the moved one; (4) a short scan, nearest its own timing
    // first.
    int64_t const L = pair.strictLo;
    int64_t const H = pair.strictHi;
    int64_t const follow = std::llround(m_depPoints[m_depPoint] * res);
    bool const inside = L < 0 && 0 < H;
    auto const add = [&](int64_t s, int group) {
        m_depQueue.emplace_back(std::clamp(s, m_depLo, m_depHi), group);
    };
    add(L, 0);
    add(H, 0);
    if (follow != 0) {
        add(L + follow, 1);
        add(H + follow, 1);
    }
    if (inside) add(0, 2);
    if (follow != 0 && inside) add(follow, 3);

    int64_t const stride =
        pair.resB > 1 ? std::max<int64_t>(1, pair.resB / DEP_SCAN_PER_TICK) : 1;
    int64_t const from =
        std::max(m_depLo, std::min(L, L + follow) - pair.resB);
    int64_t const to = std::min(m_depHi, std::max(H, H + follow) + pair.resB);
    std::vector<int64_t> scan;
    int64_t first = from / stride * stride;
    if (first < from) first += stride;
    for (int64_t s = first; s <= to; s += stride) scan.push_back(s);
    std::sort(scan.begin(), scan.end(), [](int64_t x, int64_t y) {
        return std::abs(x) != std::abs(y) ? std::abs(x) < std::abs(y) : x < y;
    });
    int added = 0;
    for (int64_t s : scan) {
        if (added >= DEP_SEARCH_LEGS) break;
        bool const queued = std::any_of(
            m_depQueue.begin(), m_depQueue.end(),
            [s](std::pair<int64_t, int> const& q) { return q.first == s; });
        if (queued) continue;
        m_depQueue.emplace_back(s, 4);
        added++;
    }
}

bool FrameWindowAnalyzer::nextDependentShift(int64_t& shift, ShiftMode& mode,
                                             int& recovery) {
    auto const& pair = m_depPairs[m_depCursor];

    // A whole-frame shift that died retimed gets its Buffer try first, as in
    // Calculate's own count (concludeShift), then with Recovery Range its
    // recovery legs (recordDependentLeg).
    recovery = 0;
    if (m_depRetry) {
        m_depRetry = false;
        shift = m_depLegShift;
        recovery = m_depRetryRecovery;
        mode = recovery != 0 ? ShiftMode::Retime : ShiftMode::Buffer;
        return true;
    }
    mode = pair.resB > 1 ? ShiftMode::Buffer : ShiftMode::Retime;
    if (m_depLo > m_depHi) return false;

    // -1: not tried here yet; 0: died; 1: survived.
    auto const result = [this](int64_t s) {
        for (auto const& t : m_depTested)
            if (t.shift == s) return t.survived ? 1 : 0;
        return -1;
    };

    // A timing that survives: the guesses in order, a group at a time.
    while (m_depQueueAt < m_depQueue.size()) {
        auto const [s, group] = m_depQueue[m_depQueueAt];
        if (m_depFound && group != m_depQueueGroup) {
            // One edge of its own window survived and the other didn't: the
            // window may have moved along with the input before, and those
            // guesses (next) would give both its edges.
            int ownSurvived = 0;
            for (auto const& q : m_depQueue)
                if (q.second == 0 && result(q.first) == 1) ownSurvived++;
            bool const moved =
                m_depQueueGroup == 0 && group == 1 && ownSurvived == 1;
            if (!moved) break;
        }
        m_depQueueAt++;
        if (result(s) != -1) continue;
        m_depQueueGroup = group;
        m_depProbe = DepProbe::Find;
        shift = s;
        return true;
    }
    if (!m_depFound) return false;

    // GucciBot (2026-10-23): its window here is the unbroken run around the
    // timing nearest its own that survived, as Calculate's count is the run
    // around its own. Both edges of its own window can survive with its own
    // timing dead in between, so that timing, when it lies between two that
    // survived and hasn't been tried, is tried first.
    if (!m_depAnchored) {
        bool have = false;
        int64_t lowest = 0;
        int64_t highest = 0;
        int64_t nearest = 0;
        for (auto const& t : m_depTested) {
            if (!t.survived) continue;
            if (!have || std::abs(t.shift) < std::abs(nearest))
                nearest = t.shift;
            lowest = have ? std::min(lowest, t.shift) : t.shift;
            highest = have ? std::max(highest, t.shift) : t.shift;
            have = true;
        }
        if (lowest < 0 && 0 < highest && result(0) == -1) {
            m_depProbe = DepProbe::Find;
            shift = 0;
            return true;
        }
        m_depSurvivor = nearest;
        m_depAnchored = true;
    }

    // From it, each edge of its window: one unit past the edge first (an
    // edge that didn't move takes one test), then walked a unit at a time,
    // or for slots galloped out and bisected back (Bisect edges, as the
    // count's sub-tick pass). What's been tried already says where to start.
    // GucciBot (2026-10-23): a walk goes from it through every unit, as the
    // count's does, so a timing inside the window that dies ends the window
    // there; only galloping takes the window as whole between timings it
    // tested, as the count's Bisect edges does.
    bool const halve = pair.resB > 1 && m_subframeBisect->inner() &&
                       !m_fullRangeSweep->inner();
    int64_t const s0 = m_depSurvivor;

    if (!m_depLowDone && !halve) {
        int64_t t = s0 - 1;
        while (t >= m_depLo && result(t) == 1) t--;
        if (t >= m_depLo && result(t) == -1) {
            shift = t;
            m_depProbe = DepProbe::Low;
            return true;
        }
        m_depLowDone = true;
        m_depLowEdge = t + 1;
        m_depLowClipped = t < m_depLo;
    }
    if (!m_depHighDone && !halve) {
        int64_t t = s0 + 1;
        while (t <= m_depHi && result(t) == 1) t++;
        if (t <= m_depHi && result(t) == -1) {
            shift = t;
            m_depProbe = DepProbe::High;
            return true;
        }
        m_depHighDone = true;
        m_depHighEdge = t - 1;
        m_depHighClipped = t > m_depHi;
    }

    if (!m_depLowDone) {
        bool dead = false;
        int64_t deadAt = 0;
        for (auto const& t : m_depTested)
            if (!t.survived && t.shift < s0 && (!dead || t.shift > deadAt)) {
                dead = true;
                deadAt = t.shift;
            }
        int64_t alive = s0;
        for (auto const& t : m_depTested)
            if (t.survived && t.shift < alive && (!dead || t.shift > deadAt))
                alive = t.shift;
        if (dead && alive - deadAt <= 1) {
            m_depLowDone = true;
            m_depLowEdge = alive;
        } else if (alive <= m_depLo) {
            m_depLowDone = true;
            m_depLowEdge = alive;
            m_depLowClipped = true;
        } else {
            if (m_depLowStep <= 1)
                shift = alive - 1;
            else if (dead)
                shift = std::midpoint(deadAt, alive);
            else
                shift = std::max(m_depLo, alive - m_depLowStep);
            m_depProbe = DepProbe::Low;
            return true;
        }
    }

    if (!m_depHighDone) {
        bool dead = false;
        int64_t deadAt = 0;
        for (auto const& t : m_depTested)
            if (!t.survived && t.shift > s0 && (!dead || t.shift < deadAt)) {
                dead = true;
                deadAt = t.shift;
            }
        int64_t alive = s0;
        for (auto const& t : m_depTested)
            if (t.survived && t.shift > alive && (!dead || t.shift < deadAt))
                alive = t.shift;
        if (dead && deadAt - alive <= 1) {
            m_depHighDone = true;
            m_depHighEdge = alive;
        } else if (alive >= m_depHi) {
            m_depHighDone = true;
            m_depHighEdge = alive;
            m_depHighClipped = true;
        } else {
            if (m_depHighStep <= 1)
                shift = alive + 1;
            else if (dead)
                shift = std::midpoint(deadAt, alive);
            else
                shift = std::min(m_depHi, alive + m_depHighStep);
            m_depProbe = DepProbe::High;
            return true;
        }
    }
    return false;
}

void FrameWindowAnalyzer::launchDependentLeg(int64_t shift, ShiftMode mode,
                                             int recovery) {
    auto const& pair = m_depPairs[m_depCursor];
    size_t const aiA = m_samples[pair.a].actionIndex;
    size_t const aiB = m_samples[pair.b].actionIndex;
    bool const p2 = m_samples[pair.b].player2;

    cbf::Engine::get()->reset();
    if (!this->restoreToBranch()) return;
    this->openTrailLeg();  // GucciBot (2026-10-23): a leg starts, for the Leg Trail
    this->resetActions();

    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    auto const origin = [this](size_t k) {
        return static_cast<double>(m_originalFrames[k]) + m_originalOffsets[k];
    };
    double const aShift = m_depPoints[m_depPoint];
    double const moved =
        static_cast<double>(shift) / static_cast<double>(pair.resB);

    size_t const relA = this->pairedReleaseFor(aiA);
    this->placeAt(aiA, origin(aiA) + aShift);
    if (relA != NO_INDEX && relA != aiB)
        this->placeAt(relA, origin(relA) + aShift);

    // GucciBot (2026-10-23): the input moved the way its own count moves it
    // (beginShift): Retime takes the rest of its player's inputs along, as a
    // player who clicks late plays the rest late too; Buffer moves it with
    // its release. It used to move alone, its release left behind, so a
    // later shift held the button for less and an earlier one for longer.
    // GucciBot (2026-10-23): the 2-player fixes. Retime takes what the
    // count's Retime takes (inRetimeTail): with pairs (pairDualClicks, a
    // 1-player level) every input after it under either flag, where one click
    // moves both players; without them its player's, as before.
    if (mode == ShiftMode::Retime) {
        for (size_t k = aiB; k < actions.size(); k++)
            if (this->inRetimeTail(k, aiB, p2))
                this->placeAt(k, origin(k) + moved);
    } else {
        this->placeAt(aiB, origin(aiB) + moved);
        if (size_t const relB = this->pairedReleaseFor(aiB); relB != NO_INDEX)
            this->placeAt(relB, origin(relB) + moved);
    }

    // GucciBot (2026-10-23): a recovery leg (Recovery Range): retimed as
    // above, then the input after it, with its release, moved `recovery`
    // frames more, as beginRecovery moves it in the count's own legs.
    size_t ni = NO_INDEX;
    size_t niRel = NO_INDEX;
    if (recovery != 0)
        if (size_t const nb = this->nextSampleFor(pair.b); nb != NO_INDEX) {
            ni = m_samples[nb].actionIndex;
            niRel = this->pairedReleaseFor(ni);
            double const extra = moved + static_cast<double>(recovery);
            this->placeAt(ni, origin(ni) + extra);
            if (niRel != NO_INDEX) this->placeAt(niRel, origin(niRel) + extra);
        }
    this->syncDispatch(true);  // GucciBot (2026-10-23): the 2-player fixes, after every placement

    // As far as the count's own tests of it run: past its own release to
    // the input after (legReach, as beginShift calls it). It stopped at the
    // release before, so a short hold was judged on a 12-frame leg. A
    // recovery leg runs from the input it moved, as beginRecovery's does.
    int64_t target = 0;
    if (ni != NO_INDEX) {
        int64_t const nFrame = static_cast<int64_t>(actions[ni].m_frame);
        target = nFrame + this->legReach(ni, nFrame, niRel);
    } else {
        int64_t const bFrame = static_cast<int64_t>(actions[aiB].m_frame);
        target = bFrame + this->legReach(aiB, bFrame,
                                         this->pairedReleaseFor(aiB),
                                         m_pastNext);
    }

    m_depLegShift = shift;
    m_depLegMode = mode;
    m_depLegRecovery = ni != NO_INDEX ? recovery : 0;
    m_depLegTarget = static_cast<uint32_t>(std::max<int64_t>(target, 0));
    m_depLegActive = true;
    m_legCounter++;
    m_depPointLegs++;
    m_depPairLegs++;
    m_depLegs++;
}

void FrameWindowAnalyzer::recordDependentLeg(bool survived) {
    auto const& pair = m_depPairs[m_depCursor];
    int64_t const shift = m_depLegShift;

    FWLOG("[fw][dependent] leg {}: click {} {:+d} {} {}, click {} at {:+g}: "
          "{} (target {})",
          m_legCounter, pair.b + 1, shift, pair.resB > 1 ? "slots" : "frames",
          m_depLegRecovery != 0
              ? fmt::format("retimed, the input after it moved {:+d} more",
                            m_depLegRecovery)
          : m_depLegMode == ShiftMode::Retime ? std::string("retimed")
                                              : std::string("with its release"),
          pair.a + 1, m_depPoints[m_depPoint], survived ? "survived" : "died",
          m_depLegTarget);

    // A whole-frame shift that died retimed gets its Buffer try, as in
    // Calculate's own count (concludeShift).
    if (!survived && pair.resB <= 1 && m_depLegRecovery == 0 &&
        m_depLegMode == ShiftMode::Retime && shift != 0 &&
        this->depBufferValid(shift)) {
        m_depRetry = true;
        m_depRetryRecovery = 0;
        return;
    }
    // GucciBot (2026-10-23): then, with Recovery Range, its recovery legs, as
    // the count gives them (concludeShift, beginRecovery): its strict window
    // keeps a shift the input after it moved can save, so this one has to
    // as well, or its window here comes out narrower at every alignment and
    // the pair is flagged for nothing (the Accuracy and Absolute presets).
    if (!survived && pair.resB <= 1 && m_algo == Algorithm::RecoveryRange) {
        int const from =
            m_depLegRecovery == 0 ? -m_recovery : m_depLegRecovery + 1;
        if (int const o = this->nextDepRecovery(shift, from); o <= m_recovery) {
            m_depRetry = true;
            m_depRetryRecovery = o;
            return;
        }
    }

    m_depTested.push_back({shift, survived});
    if (!survived) return;
    m_depFound = true;

    // A gallop step that held: the next goes further, the count's own
    // Search stride after the first slot, then twice as far each time.
    if (pair.resB > 1 && m_subframeBisect->inner() &&
        !m_fullRangeSweep->inner()) {
        int64_t const stride = std::max<int64_t>(
            2, pair.resB * std::clamp(m_subframeScanPercent->inner(), 1, 100) /
                   100);
        auto const grow = [stride](int64_t step) {
            return step <= 1 ? stride : step * 2;
        };
        if (m_depProbe == DepProbe::Low)
            m_depLowStep = grow(m_depLowStep);
        else if (m_depProbe == DepProbe::High)
            m_depHighStep = grow(m_depHighStep);
    }
}

void FrameWindowAnalyzer::finishDependentPoint() {
    auto const& pair = m_depPairs[m_depCursor];

    DependentPoint pt;
    pt.at = m_depPoints[m_depPoint];
    pt.legs = m_depPointLegs;
    pt.noRoom = m_depLo > m_depHi;
    pt.survived = m_depFound && m_depLowDone && m_depHighDone;
    if (pt.survived) {
        pt.lo = m_depLowEdge;
        pt.hi = m_depHighEdge;
        pt.clippedLo = m_depLowClipped;
        pt.clippedHi = m_depHighClipped;
    }
    m_depDone.push_back(pt);

    if (pt.survived) {
        double const frames = static_cast<double>(pt.hi - pt.lo + 1) /
                              static_cast<double>(pair.resB);
        FWLOG("[fw][dependent] click {} with click {} at {:+g}: window "
              "{:+d}..{:+d} {} = {:.2f} frames{} ({} test runs)",
              pair.b + 1, pair.a + 1, pt.at, pt.lo, pt.hi,
              pair.resB > 1 ? "slots" : "frames", frames,
              pt.clippedLo || pt.clippedHi ? ", an edge stopped at its room"
                                           : "",
              pt.legs);
    } else {
        FWLOG("[fw][dependent] click {} with click {} at {:+g}: {} ({} "
              "test runs)",
              pair.b + 1, pair.a + 1, pt.at,
              pt.noRoom ? "no room for it between the inputs around it, left "
                          "out"
                        : "no timing of it survives near its own",
              pt.legs);
    }
}

void FrameWindowAnalyzer::finishDependentPair() {
    auto const& pair = m_depPairs[m_depCursor];
    auto& mk = m_results[pair.markB];
    double const res = static_cast<double>(pair.resB);
    auto const shown = [&](int64_t units) {
        double const frames = static_cast<double>(units) / res;
        return pair.resB > 1 ? fmt::format("{:.2f}", frames)
                             : fmt::format("{}", units);
    };

    // At the input before's own timing the window is Calculate's count.
    int64_t const strictW = pair.strictHi - pair.strictLo + 1;
    std::vector<int64_t> widths{strictW};
    bool independent = true;
    std::string each;
    for (auto const& pt : m_depDone) {
        // GucciBot (2026-10-23): an alignment that left it no room is left
        // out, as one that would pass another input is. Its room ends where
        // inputs that stay put begin (for a sub-tick input, which moves with
        // its release only, the input after it) or at the search distance,
        // and the input before can take all of it; in that input's own
        // count everything after it moved along, and survived. Nothing was
        // tested here, so it says nothing about whether it can be hit.
        if (pt.noRoom) {
            each += fmt::format("{}{:+g}: no room, left out",
                                each.empty() ? "" : ", ", pt.at);
            continue;
        }
        int64_t const w = pt.survived ? pt.hi - pt.lo + 1 : 0;
        widths.push_back(w);
        // Within a frame of its own count, wherever the input before is.
        if (!pt.survived || std::abs(w - strictW) > pair.resB)
            independent = false;
        each += fmt::format("{}{:+g}: {}", each.empty() ? "" : ", ", pt.at,
                            pt.survived ? shown(w) : std::string("can't be hit"));
    }

    int hit = 0;
    double sum = 0.0;
    for (int64_t w : widths)
        if (w > 0) {
            hit++;
            sum += static_cast<double>(w);
        }
    auto const [lo, hi] = std::minmax_element(widths.begin(), widths.end());

    std::string verdict;
    if (widths.size() < 2) {
        // GucciBot (2026-10-23): every alignment left out, so nothing to
        // compare it with; it keeps its own count, as a skipped pair does.
        m_depSkipped++;
        verdict = fmt::format(
            "skipped: no alignment left room for it, keeps {}",
            shown(strictW));
    } else if (independent || hit == 0) {
        m_depIndependent++;
        verdict = fmt::format(
            "independent: within a frame of its own count at every alignment "
            "measured, keeps {}",
            shown(strictW));
    } else {
        // GucciBot (2026-10-23): the average over the alignments where it
        // can still be hit (zero-width ones pulled it down), and how many of
        // them that is.
        double const mean = sum / static_cast<double>(hit) / res;
        mk.dependent = static_cast<float>(std::max(mean, 1.0 / res));
        mk.dependentMin = static_cast<float>(static_cast<double>(*lo) / res);
        mk.dependentMax = static_cast<float>(static_cast<double>(*hi) / res);
        mk.dependentCoverage =
            static_cast<float>(hit) / static_cast<float>(widths.size());
        m_depFlagged++;
        verdict = fmt::format(
            "dependent: shown as ~{:.2f}, the average where it can be hit ({} of "
            "{} alignments, min {:.2f}, max {:.2f})",
            mk.dependent, hit, widths.size(), mk.dependentMin,
            mk.dependentMax);
    }

    double const secs =
        std::chrono::duration<double>(Clock::now() - m_depPairStart).count();
    auto const line = fmt::format(
        "[fw][dependent] click {} (frame {}) after click {}: own count {}{}; "
        "with click {} at {} -> {}; {} test runs, {:.1f} s",
        pair.b + 1, mk.frame, pair.a + 1, shown(strictW),
        pair.resB > 1 ? " (sub-tick)" : "", pair.a + 1,
        each.empty() ? std::string("its own timing only") : each, verdict,
        m_depPairLegs, secs);
    log::info("{}", line);
    fwFileLog(line);

    m_depCursor++;
    m_depBaseReady = false;
    m_depLegActive = false;
    m_depDone.clear();
}

// ---- GucciBot: Juice's Alignment-Independent method, as the suggestion ----
//
// Not anticroom's. Nigel's design (2026-10-13): Calculate counts every click
// strictly, as anticroom's analyzer does; for a suspicious click -- a window
// of a frame or two right after another input, where the input before it
// may be what pins it -- it also counts it Juice's way, and the frame editor
// flags the click with "my suggestion is x frames".
//
// Juice's method (his spec, first built as GucciBot 1.x's Alignment-
// Independent mode, Version 1 scope): move the input before the click across
// every alignment its own window allows, up to Z frames either way; at each,
// measure the click, counting a timing only if the input after it can still
// be timed somewhere within Z frames too (depth-1 continuation, his VIABLE);
// group the windows that are within half again of each other, and if the
// biggest group holds at least half the alignments, its median is the
// suggestion. It is kept only when it is at least half a frame wider than
// Calculate's own count.
//
// Built on the dependent pass's machinery so it measures the way the rest of
// Calculate does: the same checkpoint a frame before the pair, the same
// placement (the input before moves with its release), the same legs and
// targets, and for a click Calculate measured sub-tick (most tight clicks are),
// the same resolution: a coarse scan at DEP_SCAN_PER_TICK points a tick, then
// the window's edges bisected. (The first version skipped sub-tick clicks
// altogether, so on VSC it found nothing: Nigel's test, 2026-10-21.)
//
// GucciBot (2026-12-29): a click can be pinned by the input after it too. A
// press is tested past its own release: a wave press whose release stays where
// the macro has it has a third of a frame, and six once the release comes a
// little later. So a click Juice's way has no answer for (no input near before
// it, one that can't move, or windows that move along with it) is measured once
// more, with the input before it where the macro has it and only the one after
// it free, both up to suggestOwnReach frames.

static int64_t suggestZ() {
    return std::clamp<int64_t>(SLSettings::get()->frameWindow.suggestZ, 1, 8);
}

// How far the click, and the input after it, go: Z, but for the measurement
// with only the input after it free (own) at least 6 frames at 240 TPS, 25 ms.
// With less than that the search, not the level, sets most of those windows.
int64_t FrameWindowAnalyzer::suggestOwnReach() const {
    return std::clamp<int64_t>(std::max<int64_t>(suggestZ(), std::llround(6.0 * m_baseTps / 240.0)), 1, 24);
}

int64_t FrameWindowAnalyzer::suggestReach() const {
    return m_sugAlign == m_sugClicks[m_sugCursor].own ? this->suggestOwnReach() : suggestZ();
}

// Whether the count played sample's tests past the input after it, so that
// input's timing can be what pins it: a press's own release (legReach passes
// over it), or any with Check Past Next Input.
bool FrameWindowAnalyzer::pinnedFromBehind(size_t sample) const {
    size_t const ai = m_samples[sample].actionIndex;
    size_t const next = this->nextActionFor(ai, m_samples[sample].player2);
    if (next == NO_INDEX) return false;
    if (m_originalFrames[next] - m_originalFrames[ai] > static_cast<uint32_t>(m_horizon))
        return false;
    return m_checkPastNext->inner() || this->pairedReleaseFor(ai) == next;
}

bool FrameWindowAnalyzer::beginSuggestPass(std::string message) {
    auto const& fw = SLSettings::get()->frameWindow;
    for (auto& mk : m_results) {
        mk.suggestion = 0.f;
        mk.suggestAlignments = 0;
        mk.suggestCoverage = 0.f;
        mk.suggestAtLeast = false;
    }
    if (!fw.suggestEnabled) return false;

    int const below = std::clamp(fw.suggestBelow, 1, 10);
    int64_t const z = suggestZ();

    // Sub-tick marks keep their window in CBF slots: beginDependentPass's scale.
    int64_t cbfRes = 1;
    if (m_subframeProbe->inner()) {
        double const hz = static_cast<double>(
            std::clamp<int64_t>(m_cbfInputHz->inner(), 240, MAX_CBF_HZ));
        cbfRes = std::clamp<int64_t>(std::llround(hz / std::max(1.0, m_baseTps)), 1,
                                     MAX_RESOLVABLE_SLOTS);
    }

    // GucciBot (2026-12-29): the clicks only the input after them goes along
    // for.
    auto const addAlone = [&](SuggestClick click) {
        if (!this->pinnedFromBehind(click.b)) return;
        size_t const aiB = m_samples[click.b].actionIndex;
        double const at = static_cast<double>(m_originalFrames[aiB]) + m_originalOffsets[aiB];
        click.alignments.assign(1, 0.0);
        click.own = 0;
        click.base = static_cast<uint32_t>(
            std::max(0.0, std::floor(at) - static_cast<double>(this->suggestOwnReach()) - 1.0));
        m_sugClicks.push_back(std::move(click));
    };

    m_sugClicks.clear();
    for (size_t b = 0; b < m_samples.size(); b++) {
        if (!this->inProbeRange(b)) continue;
        size_t const rb = this->resultFor(b);
        if (rb == NO_INDEX) continue;
        auto const& mb = m_results[rb];
        if (mb.desynced || mb.hidden || mb.unbounded || mb.window <= 0) continue;
        // GucciBot (2026-10-23): nor with a wide mark (Max Window): see
        // beginDependentPass.
        if (mb.wide) continue;

        double const strict = mb.cbf && mb.subframe > 0.f
                                  ? static_cast<double>(mb.subframe)
                                  : static_cast<double>(mb.window);
        if (strict > static_cast<double>(below)) continue;

        SuggestClick click;
        size_t const a = this->prevSampleFor(b);
        click.a = a;
        click.b = b;
        click.markB = rb;
        click.res = mb.cbf ? cbfRes : 1;
        click.strict = strict;

        size_t const ra = a == NO_INDEX ? NO_INDEX : this->resultFor(a);
        if (ra == NO_INDEX || m_samples[b].frame - m_samples[a].frame >
                                  static_cast<uint32_t>(m_horizon)) {
            addAlone(std::move(click));
            continue;
        }
        auto const& ma = m_results[ra];
        if (ma.desynced || ma.window <= 0 || ma.wide) {
            addAlone(std::move(click));
            continue;
        }
        // Where the input before it goes: every whole frame its own window
        // allows, or for one Calculate measured sub-tick, DEP_POINTS spread
        // across its window as the dependent pass places it (a tight input
        // before may not move a whole frame at all). Within Z either way.
        if (ma.cbf) {
            double const lo = std::max(-static_cast<double>(z),
                                       static_cast<double>(ma.low) / static_cast<double>(cbfRes));
            double const hi = std::min(static_cast<double>(z),
                                       static_cast<double>(ma.high) / static_cast<double>(cbfRes));
            if (hi > lo)
                for (int k = 0; k < DEP_POINTS; k++)
                    click.alignments.push_back(lo + (hi - lo) * k / (DEP_POINTS - 1));
        } else {
            // GucciBot (2026-11-10): a steered input before it moves across
            // its plain band (Suggest legs never steer), so steering changes
            // no other click's suggestion.
            int64_t const lo = std::max<int64_t>(-z, ma.havePlain ? ma.plainLow : ma.low);
            int64_t const hi = std::min<int64_t>(z, ma.havePlain ? ma.plainHigh : ma.high);
            for (int64_t s = lo; s <= hi; s++)
                click.alignments.push_back(static_cast<double>(s));
        }
        // An input before it that can't move gives nothing to compare.
        if (click.alignments.size() < 2) {
            FWLOG("[fw][suggest] click {} ({:.2f} frames): the input before it "
                  "can't move",
                  b + 1, strict);
            addAlone(std::move(click));
            continue;
        }
        // The dependent pass's checkpoint: a frame before the earliest the
        // input before the click can go.
        size_t const aiA = m_samples[a].actionIndex;
        click.base = static_cast<uint32_t>(
            std::max(0.0, std::floor(static_cast<double>(m_originalFrames[aiA]) +
                                     m_originalOffsets[aiA] + click.alignments.front()) -
                              1.0));
        m_sugClicks.push_back(std::move(click));
    }
    // GucciBot (2026-12-29): in the order their tests start. One that starts
    // before the last checkpoint costs a trip from the start of the level.
    std::stable_sort(m_sugClicks.begin(), m_sugClicks.end(),
                     [](SuggestClick const& x, SuggestClick const& y) { return x.base < y.base; });

    if (m_sugClicks.empty()) {
        FWLOG("[fw][suggest] no suspicious clicks to count Juice's way");
        return false;
    }

    log::info("[fw][suggest] counting {} suspicious click(s) Juice's way "
              "(windows of {} or fewer, Z={})",
              m_sugClicks.size(), below, z);

    m_sugFinishMessage = std::move(message);
    m_sugCursor = 0;
    m_sugBaseReady = false;
    m_sugAdvancing = false;
    m_sugLegActive = false;
    m_phase = Phase::Later;
    m_shift = 0;
    m_stageId = Stage::Suggest;
    m_stage = "suggest";
    m_status = "Counting suspicious clicks Juice's way";
    m_index = m_samples.size() - 1;
    return true;
}

bool FrameWindowAnalyzer::stepSuggest(PlayLayer* pl) {
    auto bot = Bot::get();
    auto& updater = bot->updater();
    auto& pf = bot->practiceFix();

    if (m_sugCursor >= m_sugClicks.size()) {
        this->resetActions();
        cbf::Engine::get()->reset();
        int flagged = 0;
        for (auto const& mk : m_results)
            if (mk.suggestion > 0.f) flagged++;
        m_sugFinishMessage += flagged > 0
                                  ? fmt::format(" {} suspicious click{} got a suggestion "
                                                "(Frame Editor).",
                                                flagged, flagged == 1 ? "" : "s")
                                  : std::string(" No suspicious click came out wider "
                                                "with the inputs around it moved.");
        this->finish(std::move(m_sugFinishMessage), true);
        return true;
    }

    auto const& click = m_sugClicks[m_sugCursor];

    if (!m_sugBaseReady) {
        uint32_t const base = click.base;

        if (!m_sugAdvancing) {
            cbf::Engine::get()->reset();
            this->resetActions();
            if (m_haveCheckpoint && m_saved.m_frameOffset <= base) {
                if (!this->restoreToBranch()) return true;
            } else {
                this->hardResetToStart();
            }
            m_sugAdvancing = true;
        }

        m_noclip = m_noclipNextAdvance;
        auto const r = this->stepToward(pl, base);
        m_noclip = false;
        if (r == StepResult::OutOfBudget) return false;
        m_noclipNextAdvance = false;
        m_sugAdvancing = false;

        if (r == StepResult::Died) {
            FWWARN("[fw][suggest] could not reach frame {} for click {}, "
                   "skipping it",
                   base, click.b + 1);
            m_sugCursor++;
            return true;
        }

        this->releaseCheckpoint();
        m_cpObject = pl->createCheckpoint();
        if (!m_cpObject) {
            this->finish("Could not create a checkpoint.", false);
            return true;
        }
        m_cpObject->retain();
        // Our createCheckpoint takes the checkpoint's own frame (see the same
        // call in stepDependent).
        m_saved = pf.createCheckpoint(m_cpObject, updater.getFrame());
        m_haveCheckpoint = true;

        m_sugWidths.clear();
        m_sugAlign = 0;
        m_sugBaseReady = true;
        m_index = click.b;
        this->startSuggestAlignment();
        return true;
    }

    if (!m_sugLegActive) {
        if (m_sugInCont) {
            if (m_sugContAt < m_sugContScan.size()) {
                this->launchSuggestLeg();
                return true;
            }
            // No timing of the input after it survived: a dead end.
            m_sugInCont = false;
            this->recordSuggestTest(false);
            return true;
        }

        int64_t shift = 0;
        if (this->nextSuggestShift(shift)) {
            m_sugShift = shift;
            this->launchSuggestLeg();
            return true;
        }

        // This alignment's window: the run of viable timings around the one
        // nearest the click's own, edges bisected, in frames.
        double const width =
            m_sugFound ? static_cast<double>(m_sugAlive - m_sugLow + 1) /
                             static_cast<double>(click.res)
                       : 0.0;
        m_sugWidths.push_back(width);
        FWLOG("[fw][suggest] click {} with click {} at {:+.2f}: window {:.2f} "
              "({} of {} scan shifts tried)",
              click.b + 1, click.a == NO_INDEX ? 0 : click.a + 1, click.alignments[m_sugAlign], width,
              std::count_if(m_sugViable.begin(), m_sugViable.end(),
                            [](signed char v) { return v >= 0; }),
              m_sugScan.size());

        if (++m_sugAlign >= click.alignments.size()) {
            this->finishSuggestClick();
            return true;
        }
        this->startSuggestAlignment();
        return true;
    }

    auto const r = this->stepToward(pl, m_sugLegTarget);
    if (r == StepResult::OutOfBudget) return false;
    m_sugLegActive = false;
    this->checkLegDispatch();  // GucciBot (2026-10-23): the 2-player fixes
    this->closeTrailLeg(r != StepResult::Died);  // GucciBot (2026-10-23): the Leg Trail
    this->recordSuggestLeg(r != StepResult::Died);
    return true;
}

void FrameWindowAnalyzer::startSuggestAlignment() {
    auto const& click = m_sugClicks[m_sugCursor];
    size_t const aiB = m_samples[click.b].actionIndex;
    auto const origin = [this](size_t k) {
        return static_cast<double>(m_originalFrames[k]) + m_originalOffsets[k];
    };

    double const res = static_cast<double>(click.res);
    double const aPos = click.a == NO_INDEX ? -1.0
                                            : origin(m_samples[click.a].actionIndex) +
                                                  click.alignments[m_sugAlign];
    double const bPos = origin(aiB);

    // The click's own shifts, in res units: within Z frames, after the input
    // before it (where it now is), not before the level, and before the input
    // after it -- startDependentPoint's bounds.
    int64_t const reach = this->suggestReach() * click.res;
    int64_t lo = -reach, hi = reach;
    lo = std::max<int64_t>(lo, static_cast<int64_t>(std::floor((aPos - bPos) * res)) + 1);
    lo = std::max<int64_t>(lo, static_cast<int64_t>(std::ceil(-bPos * res)));
    size_t const next = this->nextActionFor(aiB, m_samples[click.b].player2);
    if (next != NO_INDEX)
        hi = std::min<int64_t>(
            hi, static_cast<int64_t>(std::ceil((origin(next) - bPos) * res)) - 1);

    m_sugScan.clear();
    m_sugViable.clear();
    m_sugOrder.clear();
    m_sugOrderAt = 0;
    m_sugTesting = NO_INDEX;
    m_sugBest = NO_INDEX;
    m_sugLeft = m_sugRight = 0;
    m_sugEdgesSet = false;
    m_sugFound = false;
    m_sugInCont = false;
    m_sugContScan.clear();
    m_sugContAt = 0;
    m_sugContAction = next;
    if (hi < lo) return;

    // Every frame for a whole-frame click; DEP_SCAN_PER_TICK points a tick
    // for a sub-tick one, its edges bisected after (nextSuggestShift).
    int64_t const stride = std::max<int64_t>(1, click.res / DEP_SCAN_PER_TICK);
    for (int64_t t = lo; t <= hi; t += stride) m_sugScan.push_back(t);
    if (m_sugScan.back() != hi) m_sugScan.push_back(hi);
    if (lo <= 0 && hi >= 0 &&
        std::find(m_sugScan.begin(), m_sugScan.end(), 0) == m_sugScan.end()) {
        m_sugScan.push_back(0);
        std::sort(m_sugScan.begin(), m_sugScan.end());
    }

    // GucciBot (2026-11-09): the scan is tried lazily (nextSuggestShift),
    // nearest the click's own timing first, and on a tie the earlier shift
    // first: the nearest viable shift is the same one the full scan picked.
    m_sugViable.assign(m_sugScan.size(), -1);
    m_sugOrder.resize(m_sugScan.size());
    std::iota(m_sugOrder.begin(), m_sugOrder.end(), size_t{0});
    std::stable_sort(m_sugOrder.begin(), m_sugOrder.end(), [this](size_t x, size_t y) {
        return std::abs(m_sugScan[x]) < std::abs(m_sugScan[y]);
    });
}

// nextDependentShift's walk: the scan first, then each edge of the viable run
// nearest the click's own timing bisected down to one unit.
//
// GucciBot (2026-11-09): the scan, lazily. The window reads only that run --
// the viable shift nearest the click's own timing (the earlier one on a tie)
// and its viable neighbours out to the first dead shift each way -- so the
// shifts are tried nearest first until one is viable, then outward from it
// each way until a dead one, and no further. Every shift the full scan would
// have read is still tried, exactly as before; the ones skipped were legs
// whose result nothing read. On KOCMOC UNLEASHED (Nigel, 2026-11-06) the
// full scan tried 51 shifts an alignment of the first suspicious click, 33 of
// them dead at 8 legs each (the click survives its own leg, then the input
// after it fails at all 7 timings), for an answer the 6 around the click's
// own timing gave: 79 s an alignment, 7 alignments a click.
bool FrameWindowAnalyzer::nextSuggestShift(int64_t& shift) {
    if (!m_sugEdgesSet) {
        size_t const n = m_sugScan.size();
        auto const tryShift = [&](size_t i) {
            m_sugTesting = i;
            shift = m_sugScan[i];
            return true;
        };
        // The nearest viable shift: every one nearer is dead.
        while (m_sugBest == NO_INDEX && m_sugOrderAt < n) {
            size_t const i = m_sugOrder[m_sugOrderAt];
            if (m_sugViable[i] < 0) return tryShift(i);
            if (m_sugViable[i] > 0) {
                m_sugBest = m_sugLeft = m_sugRight = i;
                break;
            }
            m_sugOrderAt++;
        }
        m_sugFound = m_sugBest != NO_INDEX;
        if (!m_sugFound) {
            m_sugEdgesSet = true;
            return false;
        }
        // Its run, each way to the first dead shift or the end of the scan.
        while (m_sugLeft > 0 && m_sugViable[m_sugLeft - 1] != 0) {
            if (m_sugViable[m_sugLeft - 1] < 0) return tryShift(m_sugLeft - 1);
            m_sugLeft--;
        }
        while (m_sugRight + 1 < n && m_sugViable[m_sugRight + 1] != 0) {
            if (m_sugViable[m_sugRight + 1] < 0) return tryShift(m_sugRight + 1);
            m_sugRight++;
        }
        m_sugEdgesSet = true;

        m_sugLow = m_sugScan[m_sugLeft];
        m_sugLowDead = m_sugLeft > 0 ? m_sugScan[m_sugLeft - 1] : m_sugLow;
        m_sugAlive = m_sugScan[m_sugRight];
        m_sugDead = m_sugRight + 1 < n ? m_sugScan[m_sugRight + 1] : m_sugAlive;
    }

    if (m_sugLow - m_sugLowDead > 1) {
        shift = std::midpoint(m_sugLowDead, m_sugLow);
        return true;
    }
    if (m_sugDead - m_sugAlive > 1) {
        shift = std::midpoint(m_sugAlive, m_sugDead);
        return true;
    }
    return false;
}

void FrameWindowAnalyzer::recordSuggestTest(bool viable) {
    if (m_sugTesting != NO_INDEX) {
        m_sugViable[m_sugTesting] = viable ? 1 : 0;
        m_sugTesting = NO_INDEX;
    } else if (m_sugShift < m_sugLow) {
        (viable ? m_sugLow : m_sugLowDead) = m_sugShift;
    } else {
        (viable ? m_sugAlive : m_sugDead) = m_sugShift;
    }
}

void FrameWindowAnalyzer::buildSuggestContinuation(int64_t clickShift) {
    m_sugContScan.clear();
    m_sugContAt = 0;
    if (m_sugContAction == NO_INDEX) return;

    auto const& click = m_sugClicks[m_sugCursor];
    size_t const aiB = m_samples[click.b].actionIndex;
    size_t const aiC = m_sugContAction;
    auto const origin = [this](size_t k) {
        return static_cast<double>(m_originalFrames[k]) + m_originalOffsets[k];
    };

    int64_t const z = this->suggestReach();
    double const bPos = origin(aiB) + static_cast<double>(clickShift) /
                                          static_cast<double>(click.res);
    double const cPos = origin(aiC);
    int64_t lo = -z, hi = z;
    lo = std::max<int64_t>(lo, static_cast<int64_t>(std::floor(bPos - cPos)) + 1);
    lo = std::max<int64_t>(lo, static_cast<int64_t>(std::ceil(-cPos)));
    if (size_t const after =
            this->nextActionFor(aiC, m_samples[click.b].player2);
        after != NO_INDEX)
        hi = std::min<int64_t>(
            hi, static_cast<int64_t>(std::ceil(origin(after) - cPos)) - 1);

    // The macro's own timing first, then outward: the likeliest to work, so
    // most viable timings cost one extra leg.
    for (int64_t d = 0; d <= z; d++) {
        if (d >= lo && d <= hi) m_sugContScan.push_back(d);
        if (d > 0 && -d >= lo && -d <= hi) m_sugContScan.push_back(-d);
    }
}

void FrameWindowAnalyzer::launchSuggestLeg() {
    auto const& click = m_sugClicks[m_sugCursor];
    size_t const aiB = m_samples[click.b].actionIndex;

    cbf::Engine::get()->reset();
    if (!this->restoreToBranch()) return;
    this->openTrailLeg();  // GucciBot (2026-10-23): a leg starts, for the Leg Trail
    this->resetActions();

    auto const origin = [this](size_t k) {
        return static_cast<double>(m_originalFrames[k]) + m_originalOffsets[k];
    };

    if (m_sugAlign != click.own) {
        size_t const aiA = m_samples[click.a].actionIndex;
        double const aShift = click.alignments[m_sugAlign];
        this->placeAt(aiA, origin(aiA) + aShift);
        if (size_t const rel = this->pairedReleaseFor(aiA);
            rel != NO_INDEX && rel != aiB)
            this->placeAt(rel, origin(rel) + aShift);
    }

    this->placeAt(aiB, origin(aiB) + static_cast<double>(m_sugShift) /
                                         static_cast<double>(click.res));

    size_t target = aiB;
    if (m_sugInCont) {
        size_t const aiC = m_sugContAction;
        this->placeAt(aiC, origin(aiC) +
                               static_cast<double>(m_sugContScan[m_sugContAt]));
        target = aiC;
    }
    this->syncDispatch(true);  // GucciBot (2026-10-23): the 2-player fixes

    // launchDependentLeg's target: the input, then up to the next one less
    // the slack, at least MIN_HORIZON, at most the horizon (legReach). Not
    // with Check Past Next Input: the continuation above already tests the
    // input after it, and the suggestion stays apart from the count.
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    int64_t const tFrame = static_cast<int64_t>(actions[target].m_frame);
    int64_t const reach = this->legReach(target, tFrame, NO_INDEX);

    m_sugLegTarget = static_cast<uint32_t>(std::max<int64_t>(tFrame + reach, 0));
    m_sugLegActive = true;
    m_legCounter++;
}

void FrameWindowAnalyzer::recordSuggestLeg(bool survived) {
    if (!m_sugInCont) {
        if (!survived) {
            this->recordSuggestTest(false);
            return;
        }
        // It reached its own target. It counts only if the input after it can
        // still be timed (Juice's depth-1 continuation).
        this->buildSuggestContinuation(m_sugShift);
        if (m_sugContScan.empty()) {
            this->recordSuggestTest(true);
            return;
        }
        m_sugInCont = true;
        return;
    }

    if (survived) {
        m_sugInCont = false;
        this->recordSuggestTest(true);
        return;
    }
    m_sugContAt++;
}

void FrameWindowAnalyzer::finishSuggestClick() {
    auto& click = m_sugClicks[m_sugCursor];
    auto& mk = m_results[click.markB];

    // Juice's grouping: windows within half again of the group's smallest
    // count as one size; a window of 0 only groups with 0.
    std::vector<double> w = m_sugWidths;
    if (click.own != NO_INDEX) w.resize(click.own);
    std::sort(w.begin(), w.end());
    size_t bestStart = 0, bestLen = 0;
    bool tie = false;
    for (size_t i = 0; i < w.size();) {
        size_t j = i + 1;
        while (j < w.size() && (w[i] <= 0.0 ? w[j] <= 0.0 : w[j] <= w[i] * 1.5)) j++;
        size_t const len = j - i;
        if (len > bestLen) {
            bestStart = i;
            bestLen = len;
            tie = false;
        } else if (len == bestLen) {
            tie = true;
        }
        i = j;
    }

    mk.suggestion = 0.f;
    mk.suggestAlignments = static_cast<int>(w.size());
    mk.suggestCoverage =
        w.empty() ? 0.f
                  : static_cast<float>(bestLen) / static_cast<float>(w.size());

    double median = 0.0;
    if (bestLen > 0) {
        size_t const mid = bestStart + bestLen / 2;
        median = bestLen % 2 == 1 ? w[mid] : 0.5 * (w[mid - 1] + w[mid]);
    }

    // Two groups of the same size is no answer, and a group under half the
    // alignments isn't dominant. A suggestion under half a frame wider than
    // Calculate's own count says nothing new.
    bool const dominant = !tie && bestLen * 2 >= w.size() && w.size() >= 2;
    double own = 0.0;
    if (dominant && median >= click.strict + 0.5) {
        mk.suggestion = static_cast<float>(std::round(median * 100.0) / 100.0);
    } else if (this->pinnedFromBehind(click.b)) {
        if (click.own == NO_INDEX) {
            // No answer that way: once more, with only the input after it free.
            click.own = click.alignments.size();
            click.alignments.push_back(0.0);
            m_sugAlign = click.own;
            this->startSuggestAlignment();
            return;
        }
        own = m_sugWidths[click.own];
        if (own >= click.strict + 0.5) {
            mk.suggestion = static_cast<float>(std::round(own * 100.0) / 100.0);
            mk.suggestAlignments = 1;
            mk.suggestCoverage = 1.f;
            int64_t const reach = this->suggestOwnReach() * click.res;
            mk.suggestAtLeast = m_sugScan[m_sugLeft] <= -reach || m_sugScan[m_sugRight] >= reach;
        }
    }

    std::string all;
    for (double x : m_sugWidths)
        all += fmt::format("{}{:.2f}", all.empty() ? "" : " ", x);
    log::info("[fw][suggest] click {} (frame {}): strict {:.2f}, Juice's way {:.2f} "
              "over {} alignment(s) [{}], group {}/{}, the one after it free {}{}",
              click.b + 1, mk.frame, click.strict, median, w.size(), all, bestLen,
              w.size(), click.own == NO_INDEX ? "-" : fmt::format("{:.2f}", own),
              mk.suggestion > 0.f ? " -> suggested" : tie ? " (tie)" : "");

    m_sugCursor++;
    m_sugBaseReady = false;
    m_sugLegActive = false;
    m_sugWidths.clear();
}

// ---- The middle path ---------------------------------------------------------
//
// GucciBot (2026-12-27): Juice's idea (2026-11-22), and DenisGMD's (12-11). The
// macro is gone through front to back. Every input goes to the middle of its
// window and the next one is measured from there, so in the copy each input has
// as much room as there is on both sides, and none counts as tight only
// because the one before it was early or late.
//
// An input's window is Calculate's own count of it: the same test runs, with
// everything after it moved along (Retime), or with it alone when that dies
// (Buffer), up to the next input. In a window with gaps it's the run the
// macro's own timing is in (Juice).
//
// The plain middle can leave the next input a tighter window than the macro
// has (Sonic Wave: 6 windows of 5 frames or fewer became 11), so an input goes
// where it and the one after it are both hit most often, by someone whose
// clicks are off by 10 ms (middle::Choice): its middle whenever the next one
// has room from there. When there's no way on from any of its timings, the
// input before it tries the rest of its own, and after a while the inputs
// before it go back to the macro's own timing, two, four, eight and so on:
// from where the path is the macro's own again, the macro's own clicks get
// through.
//
// One input ahead isn't always enough: Bloodbath's path came out harder than
// the macro at a few spots. So where a window is tighter than the macro has it
// (by the macro's own count, which goes first), the macro's own timing over the
// last 2, 4, 8 and 16 inputs is tried, and the better stretch stays
// (middleOwn).
//
// Whole ticks only, an input inside a tick keeps its place in it. What isn't
// measured on its own (a release that can't matter, the rest of a tick's
// presses, a dual's other half) goes with its input. The inputs keep their
// order: one that goes past the next one's timing pushes that one ahead of it
// (it's placed from there in its turn), and none goes past a TPS change.

// How many other places are tried to get past one spot before the inputs
// before it go back to their own timing, and over how many inputs.
static constexpr int kMiddleSteps = 24;
static constexpr size_t kMiddleDeep = 6;
// How far off the clicks of the player it's for are, in milliseconds: about
// what the total difficulty's player has after ten hours on a level.
static constexpr double kMiddleSpread = 10.0;
// How many inputs of the macro's own are tried where the path is worse.
static constexpr size_t kMiddleOwn = 16;

struct FrameWindowAnalyzer::MiddleSpot {
    size_t at = 0;
    geode::Ref<CheckpointObject> object;
    SavedCheckpoint saved;
};

FrameWindowAnalyzer::Report FrameWindowAnalyzer::startMiddle(PlayLayer* pl) {
    std::vector<FrameWindowMark> marks;
    if (std::abs(this->resultsTps() - Bot::get()->updater().m_tps) < 1e-6) marks = m_results;
    // Everything a whole run checks and sets up.
    auto report = this->startRun(pl, 0, UINT32_MAX, false);
    if (!report.ok) return report;
    m_mid = {};
    m_mid.on = true;
    m_mid.marks = std::move(marks);
    m_mid.original = m_originalFrames;
    m_midLine.clear();
    m_midEnded = false;
    report.message = "Looking for the middle path.";
    return report;
}

// The capture pass is through (tick).
void FrameWindowAnalyzer::beginMiddle() {
    size_t const n = m_samples.size();
    m_mid.counted.assign(m_originalFrames.size(), 0);
    for (auto const& s : m_samples) m_mid.counted[s.actionIndex] = 1;
    m_mid.spread = std::max(kMiddleSpread * m_baseTps / 1000.0, 0.3);
    m_mid.place.assign(n, 0);
    m_mid.held.assign(n, 0);
    m_mid.tries.assign(n, {});
    m_mid.tryAt.assign(n, 0);
    m_mid.run.assign(n, {0, 0});
    m_mid.chance.assign(n, 1.0);
    m_mid.ownBest.assign(n, -1.0);
    m_mid.ownAt.assign(n, -1.0);
    std::map<std::tuple<uint32_t, bool, bool>, FrameWindowMark const*> counted;
    for (auto const& mark : m_mid.marks)
        if (!mark.desynced && !mark.manual && mark.holes == 0 && mark.low <= 0 && mark.high >= 0)
            counted[{mark.frame, mark.player2, mark.release}] = &mark;
    for (size_t i = 0; i < n; i++)
        if (auto const it = counted.find({m_samples[i].frame, m_samples[i].player2, m_samples[i].release});
            it != counted.end()) {
            auto const& mark = *it->second;
            int64_t low = mark.low, high = mark.high;
            if (mark.cbf && mark.subframe > 0.f) {
                // Counted inside the ticks, so its edges are too: the whole
                // ticks in it, as the path's own windows are.
                double const inTick = static_cast<double>(high - low + 1) / static_cast<double>(mark.subframe);
                low = static_cast<int64_t>(std::ceil(static_cast<double>(low) / inTick - 1e-6));
                high = static_cast<int64_t>(std::floor(static_cast<double>(high) / inTick + 1e-6));
            }
            m_mid.ownBest[i] = gucci::middle::lands(m_mid.spread, low, high, static_cast<double>(low + high) / 2.0);
            m_mid.ownAt[i] = gucci::middle::lands(m_mid.spread, low, high, 0.0);
        }
    m_mid.marks.clear();
    // Where the macro itself dies (a wall after the gameplay, a macro that
    // doesn't reach the end) no timing gets through: the inputs whose tests
    // run into it stay.
    m_mid.end = n;
    if (m_captureDeathFrame != UINT32_MAX)
        for (; m_mid.end > 0; m_mid.end--) {
            size_t const ai = m_samples[m_mid.end - 1].actionIndex;
            int64_t const at = m_originalFrames[ai];
            if (at + this->legReach(ai, at, this->pairedReleaseFor(ai)) < static_cast<int64_t>(m_captureDeathFrame)) break;
        }
    // Nothing left from a run that stopped in the middle of an input, and no
    // run of these is meant to retrace the recorded path.
    this->clearSteer();
    this->clearSubtickSeed();
    m_testActive = false;
    m_recoveryActive = false;
    m_entryActive = false;
    m_entryDone = false;
    m_entryOffset = 0;
    m_fine = 1;
    cbf::Engine::get()->reset();
    m_phase = Phase::Later;
    m_shift = 1;
    m_stage = "middle";
    m_status = "Looking for the middle path";
    m_stageId = Stage::Middle;
}

// The release that goes with a press: its own, unless that one is measured
// itself or is on the press's tick with others (followPartner moves those).
size_t FrameWindowAnalyzer::middleRelease(size_t sample) const {
    size_t const ai = m_samples[sample].actionIndex;
    size_t const rel = this->pairedReleaseFor(ai);
    if (rel == NO_INDEX || m_mid.counted[rel] || this->inClickTick(rel, ai)) return NO_INDEX;
    return rel;
}

// Input `sample` this many ticks from its own timing, with what goes with it.
void FrameWindowAnalyzer::placeMiddle(size_t sample, int64_t shift) {
    if (shift == 0) return;  // (the actions stand on the line, this one on its own timing)
    auto& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    auto const own = [this](size_t k) { return static_cast<int64_t>(m_mid.original[k]); };
    size_t const ai = m_samples[sample].actionIndex;
    int64_t const press = std::max<int64_t>(own(ai) + shift, 0);
    actions[ai].m_frame = static_cast<uint64_t>(press);
    this->followPartner(ai);

    size_t const rel = this->middleRelease(sample);
    if (rel == NO_INDEX) return;
    // The click keeps its length as far as what's around the release lets it.
    int64_t at = own(rel) + shift;
    for (size_t k = rel + 1; k < actions.size(); k++) {
        if (k == this->partnerOf(rel)) continue;
        bool const apart = isMeasurableInput(actions[k]) && actions[k].m_player2 == actions[rel].m_player2 &&
                           own(k) != own(rel);
        at = std::min(at, static_cast<int64_t>(actions[k].m_frame) - (apart ? 1 : 0));
        break;
    }
    at = std::max(at, press + (own(rel) > own(ai) ? 1 : 0));
    if (rel > 0) at = std::max(at, static_cast<int64_t>(actions[rel - 1].m_frame));
    actions[rel].m_frame = static_cast<uint64_t>(at);
    this->followPartner(rel);
}

// Whether actions j and k, one after the other in the macro, need a tick
// between them: the same player's, and the macro doesn't have them on one tick.
bool FrameWindowAnalyzer::middleApart(size_t j, size_t k) const {
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    return isMeasurableInput(actions[j]) && isMeasurableInput(actions[k]) &&
           actions[j].m_player2 == actions[k].m_player2 && m_mid.original[j] != m_mid.original[k];
}

// How far input `sample` can go each way with the actions before it as they
// stand. The ones after it make way.
void FrameWindowAnalyzer::middleBounds(size_t sample, int64_t& from, int64_t& to) const {
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    auto const own = [this](size_t k) { return static_cast<int64_t>(m_mid.original[k]); };
    size_t const ai = m_samples[sample].actionIndex;
    from = -static_cast<int64_t>(m_sweep);
    to = m_sweep;
    for (size_t k = ai; k-- > 0;) {
        if (k == this->partnerOf(ai)) continue;
        from = std::max(from, static_cast<int64_t>(actions[k].m_frame) + (this->middleApart(k, ai) ? 1 : 0) - own(ai));
        // (as far back as the same player's last one: the other player's may
        // be on its tick)
        if (actions[k].m_player2 == actions[ai].m_player2 && isMeasurableInput(actions[k])) break;
    }
    // (beginClick's startRoom: an input on frame 1 has nothing before it to start from.)
    from = std::max<int64_t>(from, (this->dispatchesByFrame() ? 1 : 0) - own(ai));
    for (size_t k = ai + 1; k < actions.size(); k++)
        if (!isMeasurableInput(actions[k])) {
            to = std::min(to, own(k) - own(ai) - static_cast<int64_t>(k - ai - 1));
            break;
        }
}

// The input being tested can be there without the ones after it moving along:
// it doesn't go past the next one.
bool FrameWindowAnalyzer::middleAlone() {
    this->resetActions();
    size_t sample = m_mid.at;
    if (m_mid.step == Middle::Step::Next) this->placeMiddle(sample++, m_mid.from);
    this->placeMiddle(sample, m_mid.shift);
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    bool ok = true;
    size_t last[2] = {NO_INDEX, NO_INDEX};
    for (size_t k = 0; k < actions.size() && ok; k++) {
        ok = k == 0 || actions[k].m_frame >= actions[k - 1].m_frame;
        if (!isMeasurableInput(actions[k])) continue;
        size_t& before = last[actions[k].m_player2 ? 1 : 0];
        if (before != NO_INDEX && this->middleApart(before, k) && actions[k].m_frame <= actions[before].m_frame)
            ok = false;
        before = k;
    }
    this->resetActions();
    return ok;
}

// The macro with every input so far at its place, as the frames every test
// starts from and is put back to.
void FrameWindowAnalyzer::middleLine() {
    m_originalFrames = m_mid.original;
    this->resetActions();
    for (size_t i = 0; i < m_mid.at && i < m_mid.place.size(); i++) this->placeMiddle(i, m_mid.place[i]);
    auto& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    size_t last[2] = {NO_INDEX, NO_INDEX};
    for (size_t k = 0; k < actions.size(); k++) {
        // What an input went past makes way.
        if (isMeasurableInput(actions[k])) {
            uint64_t at = actions[k].m_frame;
            if (k > 0) at = std::max<uint64_t>(at, actions[k - 1].m_frame);
            size_t& before = last[actions[k].m_player2 ? 1 : 0];
            if (before != NO_INDEX)
                at = std::max<uint64_t>(at, actions[before].m_frame + (this->middleApart(before, k) ? 1 : 0));
            actions[k].m_frame = at;
            before = k;
        }
        m_originalFrames[k] = static_cast<uint32_t>(actions[k].m_frame);
    }
    this->resetActions();
}

// One test: this input m_mid.shift ticks from its own timing (Own), or the one
// after it there while this one is where it's looked at from (Next).
void FrameWindowAnalyzer::middleLeg() {
    cbf::Engine::get()->reset();
    this->resetActions();
    if (!this->restoreToBranch()) return;
    this->openTrailLeg();

    auto& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    size_t sample = m_mid.at;
    if (m_mid.step == Middle::Step::Next) this->placeMiddle(sample++, m_mid.from);
    if (m_mid.alone) {
        this->placeMiddle(sample, m_mid.shift);
    } else {
        for (size_t k = 0; k < actions.size(); k++)
            if (this->inRetimeTail(k, m_samples[sample].actionIndex, m_samples[sample].player2))
                actions[k].m_frame = static_cast<uint64_t>(
                    std::max<int64_t>(static_cast<int64_t>(m_mid.original[k]) + m_mid.shift, 0));
    }
    this->syncDispatch(true);

    size_t const ai = m_samples[sample].actionIndex;
    int64_t const at = static_cast<int64_t>(actions[ai].m_frame);
    m_mid.target =
        static_cast<uint32_t>(std::max<int64_t>(at + this->legReach(ai, at, this->pairedReleaseFor(ai)), 0));
    m_mid.leg = true;
    m_legCounter++;
}

// This input `place` ticks from its own timing: how much room does the one
// after it have from there?
void FrameWindowAnalyzer::middleAfter(int64_t place) {
    size_t const i = m_mid.at;
    m_mid.from = place;
    m_mid.alone = false;
    m_mid.step = Middle::Step::Next;
    int64_t const at = static_cast<int64_t>(m_samples[i].frame) + place;
    if (i + 1 >= m_mid.end || static_cast<int64_t>(m_samples[i + 1].frame) - at > m_horizon) {
        this->middleStay(place);  // nothing after it, or too far on for this one's tests
        return;
    }
    this->resetActions();
    this->placeMiddle(i, place);
    int64_t from = 0, to = 0;
    this->middleBounds(i + 1, from, to);
    this->resetActions();
    m_mid.after.begin(from, to, gucci::middle::sureWidth(m_mid.spread));
}

// This input has its place. On to the next one.
void FrameWindowAnalyzer::middleStay(int64_t shift) {
    FWLOG("[fw][middle] input {}/{} frame={}: {:+d}{}", m_mid.at + 1, m_mid.end, m_samples[m_mid.at].frame, shift,
          m_mid.held[m_mid.at]
              ? " (kept)"
              : fmt::format(" in {:+d}..{:+d}, next {}, try {}", m_mid.own.low(), m_mid.own.high(),
                            m_mid.knownFor == m_mid.at + 1 ? m_mid.known.high() - m_mid.known.low() + 1 : 0,
                            m_mid.tryAt[m_mid.at] + 1));
    m_mid.place[m_mid.at] = shift;
    auto const& run = m_mid.run[m_mid.at];
    m_mid.chance[m_mid.at] = m_mid.held[m_mid.at]
                                 ? std::max(m_mid.ownAt[m_mid.at], 0.0)
                                 : gucci::middle::lands(m_mid.spread, run.first, run.second, static_cast<double>(shift));
    if (m_mid.knownFor != m_mid.at + 1) m_mid.knownFor = NO_INDEX;
    m_mid.again = false;  // (only this input was gone back to)
    m_mid.at++;
    m_index = std::min(m_mid.at, m_samples.size() - 1);
    m_mid.step = Middle::Step::Go;
    if (m_mid.at > m_mid.stuck) {
        m_mid.steps = 0;
        m_mid.back = 0;
    }
    this->middleLine();
}

// No way on from this input with the ones before it where they are.
void FrameWindowAnalyzer::middleBack(bool otherPlaces) {
    size_t const i = m_mid.at;
    m_mid.stuck = std::max(m_mid.stuck, i);
    m_mid.again = false;
    m_mid.knownFor = NO_INDEX;
    size_t to = NO_INDEX;
    if (otherPlaces && m_mid.steps < kMiddleSteps)
        for (size_t j = i; j-- > 0 && i - j <= kMiddleDeep && !m_mid.held[j];)
            if (m_mid.tryAt[j] + 1 < m_mid.tries[j].size()) {
                to = j;
                break;
            }
    if (to != NO_INDEX) {
        m_mid.steps++;
        m_mid.tryAt[to]++;
        m_mid.again = true;
    } else {
        m_mid.back = m_mid.back == 0 ? 2 : m_mid.back * 2;
        to = i > m_mid.back ? i - m_mid.back : 0;
        if (to == 0 && std::all_of(m_mid.held.begin(), m_mid.held.begin() + i, [](char h) { return h != 0; })) {
            // The macro's own clicks, from the start, and still no way on.
            FWLOG("[fw][middle] input {} frame={}: the macro itself dies here", i + 1,
                  m_samples[std::min(i, m_samples.size() - 1)].frame);
            m_mid.end = i;
            m_mid.step = Middle::Step::Go;
            this->middleLine();
            this->releaseCheckpoint();
            return;
        }
        for (size_t k = to; k < i; k++) m_mid.held[k] = 1;
    }
    FWLOG("[fw][middle] no way on at input {} frame={}: back to input {}{}", i + 1,
          m_samples[std::min(i, m_samples.size() - 1)].frame, to + 1,
          m_mid.again ? ", its next place" : ", the macro's own timing from there");
    for (size_t k = m_mid.again ? to + 1 : to; k < m_mid.place.size(); k++) {
        m_mid.place[k] = 0;
        m_mid.tries[k].clear();
        m_mid.tryAt[k] = 0;
    }
    this->middleRewind(to);
}

// On from input `to` again, from the game as it was before it if that's kept
// (else from before an earlier one, or from the start). What was kept for the
// ones after it is the old path's.
void FrameWindowAnalyzer::middleRewind(size_t to) {
    while (!m_mid.spots.empty() && m_mid.spots.back()->at > to) m_mid.spots.pop_back();
    this->releaseCheckpoint();
    if (!m_mid.spots.empty()) {
        m_cpObject = m_mid.spots.back()->object.data();
        m_cpObject->retain();
        m_saved = m_mid.spots.back()->saved;
        m_haveCheckpoint = true;
    }
    m_mid.at = to;
    m_index = std::min(to, m_samples.size() - 1);
    m_mid.step = Middle::Step::Go;
    m_mid.going = false;
    m_mid.knownFor = NO_INDEX;
    this->middleLine();
}

// The window the path leads to is known (`found`: there is one). Where it's
// tighter than the macro has it: do the macro's own clicks over the last few
// inputs get a better one? What counts is how often the stretch is hit as a
// whole. True while one is being tried; false when this input can be placed,
// on the path that stays.
bool FrameWindowAnalyzer::middleOwn(bool found) {
    auto& t = m_mid.trial;
    size_t const i = t.on ? t.at : m_mid.at;
    double const here = found ? gucci::middle::lands(m_mid.spread, m_mid.own.low(), m_mid.own.high(),
                                                     static_cast<double>(m_mid.own.low() + m_mid.own.high()) / 2.0)
                              : 0.0;
    auto const worth = [&] {
        double sum = std::log(std::max(here, 1e-9));
        for (size_t k = i > kMiddleOwn ? i - kMiddleOwn : 0; k < i; k++)
            sum += std::log(std::max(m_mid.chance[k], 1e-9));
        return sum;
    };
    bool const good = here >= m_mid.ownBest[i] - 0.02;
    MiddleWay& way = m_mid;
    if (!t.on) {
        if (good || m_mid.ownBest[i] < 0.0 || m_mid.tried == i || i == 0) return false;
        t.on = true;
        t.good = false;
        t.at = i;
        t.back = 0;
        t.first = t.best = way;
        t.worth = worth();
    } else if (double const now = worth(); found && now > t.worth + 0.01) {
        t.best = way;
        t.worth = now;
        t.good = good;
    }
    size_t room = 0;
    while (room < kMiddleOwn && room < i && m_mid.ownAt[i - room - 1] >= 0.0) room++;
    if (!t.good && t.back < room) {
        t.back = std::min(room, t.back == 0 ? size_t{2} : t.back * 2);
        way = t.first;
        for (size_t k = i - t.back; k < i; k++) {
            m_mid.held[k] = 1;
            m_mid.place[k] = 0;
            m_mid.tries[k].clear();
            m_mid.tryAt[k] = 0;
        }
        this->middleRewind(i - t.back);
        return true;
    }
    way = t.best;
    FWLOG("[fw][middle] input {} frame={}: tighter than the macro's own, {}", i + 1, m_samples[i].frame,
          m_mid.held[i - 1] ? "its own clicks before it are better" : "and its own clicks before it aren't better");
    t = {};
    m_mid.tried = i;
    this->middleRewind(i);
    m_mid.step = Middle::Step::Own;  // (its timings are known: on to where it goes)
    m_mid.again = m_mid.alone = false;
    return false;
}

bool FrameWindowAnalyzer::stepMiddle(PlayLayer* pl) {
    using Step = Middle::Step;
    auto bot = Bot::get();
    auto& updater = bot->updater();

    if (m_mid.leg) {
        auto const r = this->stepToward(pl, m_mid.target);
        if (r == StepResult::OutOfBudget) return false;
        bool const works = r != StepResult::Died;
        m_mid.leg = false;
        this->checkLegDispatch();
        this->closeTrailLeg(works);
        if (!works && !m_mid.alone && m_mid.shift != 0 && this->middleAlone()) {
            m_mid.alone = true;
            this->middleLeg();
        } else {
            m_mid.alone = false;
            (m_mid.step == Step::Next ? m_mid.after : m_mid.own).result(works);
        }
        return true;
    }

    if (m_mid.step != Step::Check && m_mid.at >= m_mid.end) {
        m_mid.step = Step::Check;
        m_mid.going = false;
    }
    size_t const i = m_mid.at;
    switch (m_mid.step) {
        case Step::Go: {
            int64_t from = 0, to = 0;
            if (!m_mid.going) this->resetActions();
            this->middleBounds(i, from, to);
            if (from > to || (m_mid.held[i] && from > 0)) {
                // The one before it is in its way.
                if (m_mid.trial.on)
                    this->middleOwn(false);
                else
                    this->middleBack();
                return true;
            }
            uint32_t const base =
                static_cast<uint32_t>(std::max<int64_t>(static_cast<int64_t>(m_samples[i].frame) + from - 1, 0));
            if (!m_mid.going) {
                cbf::Engine::get()->reset();
                this->resetActions();
                if (m_haveCheckpoint && m_saved.m_frameOffset <= base) {
                    if (!this->restoreToBranch()) return true;
                } else {
                    this->hardResetToStart();
                }
                m_noclipNextAdvance = false;  // it dies here as anywhere else
                m_mid.going = true;
            }
            auto const r = this->stepToward(pl, base);
            if (r == StepResult::OutOfBudget) return false;
            m_mid.going = false;
            if (r == StepResult::Died) {
                if (m_mid.trial.on)
                    this->middleOwn(false);
                else
                    this->middleBack();
                return true;
            }
            this->releaseCheckpoint();
            m_cpObject = pl->createCheckpoint();
            if (!m_cpObject) {
                this->finish("Could not create a checkpoint.", false);
                return true;
            }
            m_cpObject->retain();
            m_saved = bot->practiceFix().createCheckpoint(m_cpObject, updater.getFrame());
            m_haveCheckpoint = true;
            while (!m_mid.spots.empty() && m_mid.spots.back()->at >= i) m_mid.spots.pop_back();
            m_mid.spots.push_back(std::make_shared<MiddleSpot>(MiddleSpot{i, m_cpObject, m_saved}));
            if (m_mid.spots.size() > kMiddleOwn + 1) m_mid.spots.erase(m_mid.spots.begin());
            this->setCameraTarget(m_samples[i].position);
            if (m_mid.held[i]) {
                this->middleStay(0);
            } else if (m_mid.again) {
                this->middleAfter(m_mid.tries[i][m_mid.tryAt[i]]);
            } else {
                // What the look from the input before it found stays known.
                if (m_mid.knownFor == i && m_mid.known.from() == from && m_mid.known.to() == to) {
                    m_mid.own = m_mid.known;
                    m_mid.own.whole();
                } else {
                    m_mid.own.begin(from, to);
                }
                m_mid.alone = false;
                m_mid.step = Step::Own;
            }
            return true;
        }
        case Step::Own:
            if (m_mid.own.next(m_mid.shift)) {
                this->middleLeg();
            } else if (this->middleOwn(m_mid.own.found())) {
                // (the macro's own clicks before it are being tried)
            } else if (m_mid.own.found()) {
                m_mid.run[i] = {m_mid.own.low(), m_mid.own.high()};
                m_mid.tries[i] = gucci::middle::places(m_mid.own.low(), m_mid.own.high());
                m_mid.tryAt[i] = 0;
                m_mid.knownFor = NO_INDEX;
                m_mid.pick.begin(m_mid.own.low(), m_mid.own.high(), m_mid.spread);
                int64_t place = 0;
                m_mid.pick.next(place);  // its middle
                this->middleAfter(place);
            } else {
                this->middleBack();
            }
            return true;
        case Step::Next:
            if (m_mid.after.next(m_mid.shift)) {
                this->middleLeg();
            } else if (m_mid.again) {
                // Back here because there was no way on later: the next one of
                // its timings from which there is.
                if (m_mid.after.found()) {
                    m_mid.again = false;
                    this->middleStay(m_mid.from);
                } else if (++m_mid.tryAt[i] < m_mid.tries[i].size()) {
                    this->middleAfter(m_mid.tries[i][m_mid.tryAt[i]]);
                } else {
                    this->middleBack();
                }
            } else {
                m_mid.pick.result(m_mid.after.found(), m_mid.after.low(), m_mid.after.high());
                if (m_mid.pick.led()) {
                    m_mid.known = m_mid.after;
                    m_mid.knownFor = i + 1;
                }
                int64_t place = 0;
                if (m_mid.pick.next(place)) {
                    this->middleAfter(place);
                } else if (m_mid.pick.found()) {
                    m_mid.tries[i] = m_mid.pick.order();
                    this->middleStay(m_mid.pick.best());
                } else {
                    this->middleBack();
                }
            }
            return true;
        case Step::Check: {
            // As a playback plays it: from the start, to where the capture
            // pass went, or to where the macro itself dies.
            uint32_t last = m_mid.end < m_samples.size() ? std::max<uint32_t>(m_samples[m_mid.end].frame, 1) - 1
                            : m_capturePath.empty()      ? 0u
                                                         : static_cast<uint32_t>(m_capturePath.size() - 1);
            bool const dies = m_captureDeathFrame != UINT32_MAX;
            if (dies) last = std::min(last, std::max<uint32_t>(m_captureDeathFrame, 1) - 1);
            if (!m_mid.going) {
                cbf::Engine::get()->reset();
                this->resetActions();
                this->hardResetToStart();
                m_noclipNextAdvance = false;
                m_mid.going = true;
            }
            auto const r = this->stepToward(pl, last);
            if (r == StepResult::OutOfBudget) return false;
            m_mid.going = false;
            if (r != StepResult::Died) {
                this->finishMiddle(true);
                return true;
            }
            uint32_t const at = updater.getFrame();
            if (dies && m_mid.end > 0) {
                // Past everything that was tested, on the way to where the
                // macro dies too.
                size_t const ai = m_samples[m_mid.end - 1].actionIndex;
                int64_t const from = m_originalFrames[ai];
                if (static_cast<int64_t>(at) > from + this->legReach(ai, from, this->pairedReleaseFor(ai))) {
                    this->finishMiddle(true);
                    return true;
                }
            }
            FWWARN("[fw][middle] played from the start, it dies at frame {} (time {})", at, m_mid.checks + 1);
            if (++m_mid.checks > 4) {
                this->finishMiddle(false);
                return true;
            }
            m_mid.at = 0;
            while (m_mid.at < m_mid.end && m_originalFrames[m_samples[m_mid.at].actionIndex] <= at) m_mid.at++;
            m_mid.spots.clear();  // the way there from what was kept was fine, so not from there
            this->middleBack(false);
            return true;
        }
    }
    return true;
}

void FrameWindowAnalyzer::finishMiddle(bool plays) {
    size_t moved = 0, kept = 0;
    for (size_t i = 0; i < m_mid.end; i++) {
        if (m_mid.place[i] != 0) moved++;
        if (m_mid.held[i]) kept++;
    }
    std::string text;
    if (!plays) {
        text = "The middle path died when it was played from the start, so there's no copy of it.";
    } else if (moved == 0) {
        text = m_mid.end == 0 ? "The macro dies before its first click, so there's no middle path."
                              : "Every click has the most room it can get already.";
    } else {
        m_midLine = m_originalFrames;
        text = fmt::format("{} of {} clicks and releases moved to where they have more room.", moved,
                           m_samples.size());
        if (kept > 0) text += fmt::format(" {} kept their own timing, as nothing else gets through there.", kept);
        if (m_mid.end < m_samples.size())
            text += fmt::format(" The macro itself dies at frame {}, so the rest stayed as it was.",
                                m_captureDeaths.empty() ? m_samples[m_mid.end].frame : m_captureDeaths.front());
    }
    log::info("[fw][middle] {} legs, {} moved, {} kept, {} of {} placed", m_legCounter, moved, kept, m_mid.end,
              m_samples.size());
    this->finish(std::move(text), !m_midLine.empty());
}

std::string FrameWindowAnalyzer::formatWindow(int window) {
    if (window <= 0) return "X";
    return fmt::format("{}", window);
}

// GucciBot (2026-10-23): band edges can be decimals, like 0.3-0.5 and 0.5-1
// for sub-tick windows (anticroom's antics-counter beta.5 changelog). A band
// whose edges are both whole numbers holds whole windows, exactly as before:
// `whole` is the caller's whole count. A band with a decimal edge holds
// `value` itself, rounded to the places the marker prints, so two markers that
// both read 0.50 land in the same band. The rules live in
// analysis/ac/band_pick.hpp (2026-11-23), with Nigel's D13 for a sub-tick
// value in a gap between two bands.
double FrameWindowAnalyzer::shownValue(double value) const {
    double const scale =
        std::pow(10.0, std::clamp(m_subframeDecimals->inner(), 0, 4));
    return std::round(value * scale) / scale;
}

FrameWindowTier const* FrameWindowAnalyzer::tierForValue(int whole,
                                                         double value) const {
    auto const& tiers = SLSettings::get()->frameWindow.tiers;
    int const at = gucci::bandpick::pick(
        tiers.size(),
        [&](size_t i) {
            return gucci::bandpick::Edges{tiers[i].minWindow, tiers[i].maxWindow};
        },
        whole, this->shownValue(value));
    return at < 0 ? nullptr : &tiers[static_cast<size_t>(at)];
}

namespace fwstore {
struct StoredMark {
    uint32_t frame = 0;
    int window = 0;
    int64_t low = 0;
    int64_t high = 0;
    bool clampedByNeighbour = false;
    bool unbounded = false;
    bool wide = false;
    float subframe = 0.f;
    bool hidden = false;
    bool player2 = false;
    bool release = false;
    bool desynced = false;
    float percent = 0.f;
    bool cbf = false;
    bool bufferAssisted = false;
    bool setupGroup = false;
    char gamemode = 'C';
    int setupLow = 0;
    int setupHigh = 0;
    int64_t hz = 0;
    bool solid = true;
    int holes = 0;
    bool saturatedLow = false;
    bool saturatedHigh = false;
    bool splitWindow = false;
    int splitShift = 0;
    bool splitChecked = false;
    float x = 0.f;
    float y = 0.f;
    float dependent = 0.f;
    float dependentMin = 0.f;
    float dependentMax = 0.f;
    float dependentCoverage = 0.f;
    float suggestion = 0.f;
    int suggestAlignments = 0;
    float suggestCoverage = 0.f;
    bool suggestAtLeast = false;
    bool manual = false;
    bool hadAuto = false;
    int autoWindow = 0;
    float autoSubframe = 0.f;
    bool autoCbf = false;
    // GucciBot (2026-11-10): Ship Steering (written only when set).
    bool steered = false;
    int steerSaved = 0;
    // GucciBot (2026-12-27): FrameWindowMark::hits (written only when known).
    gucci::visual::Hit hits[2];
    bool hitsKnown = false;
};

struct StoredMessage {
    std::string text;
    int startIndex = 0;
    int span = 1;
    float scale = 0.6f;
    float offsetY = 60.f;
    bool enabled = true;
};

struct StoredResults {
    int version = 1;
    double tps = 240.0;
    std::string level;
    std::string replay;
    int measured = 0;
    int skipped = 0;
    int desynced = 0;
    // GucciBot (2026-11-15): where a whole run over older windows stopped
    // (FrameWindowAnalyzer::recountFrom). Written only when set, so a file
    // without one reads as before, and older builds skip the key.
    uint32_t recountFrom = UINT32_MAX;
    // GucciBot (2026-11-15): FrameWindowAnalyzer::olderP2Count. Read: the
    // key, or marks that have no "wide" key (2.0.0-beta.5 and older) with one
    // carrying the player-2 flag. Written only when set.
    bool olderP2Count = false;
    // GucciBot (2026-11-17): FrameWindowAnalyzer::gdIgnoreDamage. Written
    // only when set.
    bool gdIgnoreDamage = false;
    std::vector<StoredMark> marks;
    std::vector<StoredMessage> messages;
    // GucciBot (2026-12-27): how each click can be seen (visual/meter.hpp).
    // Written only when it was measured.
    gucci::visual::Meter::Kept seen;
};
}  // namespace fwstore

namespace fwstore {

// Upstream serialised these with glaze, which works by reflection. matjson is
// Geode's own and already a GucciBot dependency, so it is used here instead of
// pulling in another library -- but it needs every field named. That makes the
// mapping below load-bearing: a field added to the structs above and not added
// here is dropped silently on save. Keep the two in step.

static matjson::Value markToJson(StoredMark const& m) {
    auto mark = matjson::makeObject({
        {"frame", (int64_t)m.frame},
        {"window", (int64_t)m.window},
        {"low", m.low},
        {"high", m.high},
        {"clampedByNeighbour", m.clampedByNeighbour},
        {"unbounded", m.unbounded},
        // GucciBot: Calculate's count stopped at Max Window (2026-10-23).
        {"wide", m.wide},
        {"subframe", (double)m.subframe},
        {"hidden", m.hidden},
        {"player2", m.player2},
        {"release", m.release},
        {"desynced", m.desynced},
        {"percent", (double)m.percent},
        {"cbf", m.cbf},
        {"bufferAssisted", m.bufferAssisted},
        {"setupGroup", m.setupGroup},
        {"gamemode", std::string(1, m.gamemode)},
        {"setupLow", (int64_t)m.setupLow},
        {"setupHigh", (int64_t)m.setupHigh},
        {"hz", m.hz},
        {"solid", m.solid},
        {"holes", (int64_t)m.holes},
        {"saturatedLow", m.saturatedLow},
        {"saturatedHigh", m.saturatedHigh},
        {"splitWindow", m.splitWindow},
        {"splitShift", (int64_t)m.splitShift},
        {"splitChecked", m.splitChecked},
        {"x", (double)m.x},
        {"y", (double)m.y},
        // The dependent-click pass's averaged window. Missing until build -ee,
        // so a reloaded macro showed its dependent clicks' strict windows.
        {"dependent", (double)m.dependent},
        {"dependentMin", (double)m.dependentMin},
        {"dependentMax", (double)m.dependentMax},
        // GucciBot: Juice's count for a suspicious click (the suggestion pass).
        {"suggestion", (double)m.suggestion},
        {"suggestAlignments", (int64_t)m.suggestAlignments},
        {"suggestCoverage", (double)m.suggestCoverage},
        {"suggestAtLeast", m.suggestAtLeast},
        // GucciBot: a window typed by hand, and Calculate's count under it.
        {"manual", m.manual},
        {"hadAuto", m.hadAuto},
        {"autoWindow", (int64_t)m.autoWindow},
        {"autoSubframe", (double)m.autoSubframe},
        {"autoCbf", m.autoCbf},
    });
    // GucciBot (2026-10-23): how much of the input before's window a ~N
    // stands on (the reworked dependent pass). Only on a click that has one,
    // so a results file without one reads exactly as before.
    if (m.dependentCoverage > 0.f)
        mark.set("dependentCoverage", (double)m.dependentCoverage);
    // GucciBot (2026-11-10): Ship Steering, the same way: a run with it off
    // writes the same file as before.
    if (m.steered) {
        mark.set("steered", true);
        mark.set("steerSaved", (int64_t)m.steerSaved);
    }
    // GucciBot (2026-12-27): before it and after it, what's hit, its side, when.
    if (m.hitsKnown) {
        auto hits = matjson::Value::array();
        for (auto const& h : m.hits)
            for (int64_t const v : {(int64_t)h.uid, (int64_t)h.side, (int64_t)h.tick}) hits.push(v);
        mark.set("hits", hits);
    }
    return mark;
}

static matjson::Value messageToJson(StoredMessage const& m) {
    return matjson::makeObject({
        {"text", m.text},
        {"startIndex", (int64_t)m.startIndex},
        {"span", (int64_t)m.span},
        {"scale", (double)m.scale},
        {"offsetY", (double)m.offsetY},
        {"enabled", m.enabled},
    });
}

static std::string toJson(StoredResults const& r) {
    std::vector<matjson::Value> marks;
    marks.reserve(r.marks.size());
    for (auto const& m : r.marks) marks.push_back(markToJson(m));

    std::vector<matjson::Value> messages;
    messages.reserve(r.messages.size());
    for (auto const& m : r.messages) messages.push_back(messageToJson(m));

    auto root = matjson::makeObject({
        {"version", (int64_t)r.version},
        {"tps", r.tps},
        {"level", r.level},
        {"replay", r.replay},
        {"measured", (int64_t)r.measured},
        {"skipped", (int64_t)r.skipped},
        {"desynced", (int64_t)r.desynced},
        {"marks", matjson::Value(marks)},
        {"messages", matjson::Value(messages)},
    });
    if (r.recountFrom != UINT32_MAX)
        root.set("recountFrom", (int64_t)r.recountFrom);
    if (r.olderP2Count) root.set("olderP2Count", true);
    if (r.gdIgnoreDamage) root.set("gdIgnoreDamage", true);
    if (!r.seen.clicks.empty()) {
        auto clicks = matjson::Value::array();
        for (auto const& [tick, c] : r.seen.clicks) {
            auto one = matjson::Value::array();
            one.push((int64_t)tick);
            for (float const v : {c.chance, c.covered, c.blends, c.clutter, c.dark, c.flash, c.late, c.percent * 0.01f})
                one.push((int64_t)std::lround(std::clamp(v, 0.f, 1.f) * 10000.f));
            clicks.push(one);
        }
        root.set("seen", matjson::makeObject({
                             {"model", (int64_t)r.seen.model},
                             {"macro", fmt::format("{:016x}", r.seen.macro)},
                             {"level", r.seen.level},
                             {"clicks", clicks},
                         }));
    }
    return root.dump();
}

// Every getter falls back to the struct's own default, so a sidecar written by
// an older build still loads with the fields it does have.
static int64_t jnum(matjson::Value const& v, std::string_view k, int64_t def) {
    auto r = v[k].as<int64_t>();
    return r.isOk() ? r.unwrap() : def;
}

static double jreal(matjson::Value const& v, std::string_view k, double def) {
    auto r = v[k].as<double>();
    return r.isOk() ? r.unwrap() : def;
}

static bool jbool(matjson::Value const& v, std::string_view k, bool def) {
    auto r = v[k].as<bool>();
    return r.isOk() ? r.unwrap() : def;
}

static std::string jstr(matjson::Value const& v, std::string_view k,
                        std::string def) {
    auto r = v[k].as<std::string>();
    return r.isOk() ? r.unwrap() : def;
}

static bool fromJson(std::string const& text, StoredResults& out) {
    // A .fwac can come from someone else (Share my windows' files carry it):
    // checked before matjson reads it (json_parse.hpp), with a value limit
    // that grows with the text (jsonguard::sized), since a long macro's own
    // file has more values than the usual limit.
    auto parsed = gucci::jsonguard::parse(text, gucci::jsonguard::sized(text.size()));
    if (!parsed.isOk()) return false;
    // Moved out, not copied: a copy is a second tree as big as the first.
    // (The marks and messages below are read in place for the same reason.)
    auto const root = std::move(parsed).unwrap();
    if (!root.isObject()) return false;

    StoredResults d;
    out.version = (int)jnum(root, "version", d.version);
    out.tps = jreal(root, "tps", d.tps);
    out.level = jstr(root, "level", d.level);
    out.replay = jstr(root, "replay", d.replay);
    out.measured = (int)jnum(root, "measured", d.measured);
    out.skipped = (int)jnum(root, "skipped", d.skipped);
    out.desynced = (int)jnum(root, "desynced", d.desynced);
    {
        int64_t const rf = jnum(root, "recountFrom", -1);
        out.recountFrom = rf >= 0 && rf < (int64_t)UINT32_MAX ? (uint32_t)rf : UINT32_MAX;
    }
    out.olderP2Count = jbool(root, "olderP2Count", false);
    out.gdIgnoreDamage = jbool(root, "gdIgnoreDamage", false);
    if (auto const& seen = root["seen"]; seen.isObject()) {
        out.seen.model = (int)jnum(seen, "model", 0);
        out.seen.macro = std::strtoull(jstr(seen, "macro", "0").c_str(), nullptr, 16);
        out.seen.level = jstr(seen, "level", "");
        if (auto const& clicks = seen["clicks"]; clicks.isArray())
            for (size_t i = 0; i < clicks.size(); i++) {
                auto const& one = clicks[i];
                if (!one.isArray() || one.size() < 9) continue;
                auto const at = [&](size_t k) { return one[k].as<int64_t>().unwrapOr(0); };
                auto const part = [&](size_t k) { return (float)std::clamp<int64_t>(at(k), 0, 10000) / 10000.f; };
                int64_t const tick = at(0);
                // By tick, each once: a file of someone else's can say anything.
                if (tick < 0 || tick >= (int64_t)UINT32_MAX ||
                    (!out.seen.clicks.empty() && tick <= (int64_t)out.seen.clicks.back().first))
                    continue;
                out.seen.clicks.emplace_back((uint32_t)tick,
                                             gucci::visual::ClickSeen{part(1), part(2), part(3), part(4), part(5),
                                                                      part(6), part(7), part(8) * 100.f});
            }
    }

    auto const& marks = root["marks"];
    if (marks.isArray()) {
        bool anyWide = false, anyP2 = false;
        // Only an object is a mark: a list of anything else makes none, and
        // room is kept only for the ones there are.
        size_t objects = 0;
        for (size_t i = 0; i < marks.size(); i++)
            objects += marks[i].isObject();
        out.marks.reserve(objects);
        for (size_t i = 0; i < marks.size(); i++) {
            auto const& j = marks[i];
            if (!j.isObject()) continue;
            StoredMark m;
            m.frame = (uint32_t)jnum(j, "frame", m.frame);
            m.window = (int)jnum(j, "window", m.window);
            m.low = jnum(j, "low", m.low);
            m.high = jnum(j, "high", m.high);
            m.clampedByNeighbour =
                jbool(j, "clampedByNeighbour", m.clampedByNeighbour);
            m.unbounded = jbool(j, "unbounded", m.unbounded);
            m.wide = jbool(j, "wide", m.wide);
            m.subframe = (float)jreal(j, "subframe", m.subframe);
            m.hidden = jbool(j, "hidden", m.hidden);
            m.player2 = jbool(j, "player2", m.player2);
            m.release = jbool(j, "release", m.release);
            m.desynced = jbool(j, "desynced", m.desynced);
            m.percent = (float)jreal(j, "percent", m.percent);
            m.cbf = jbool(j, "cbf", m.cbf);
            m.bufferAssisted = jbool(j, "bufferAssisted", m.bufferAssisted);
            m.setupGroup = jbool(j, "setupGroup", m.setupGroup);
            auto const gm = jstr(j, "gamemode", std::string(1, m.gamemode));
            if (!gm.empty()) m.gamemode = gm[0];
            m.setupLow = (int)jnum(j, "setupLow", m.setupLow);
            m.setupHigh = (int)jnum(j, "setupHigh", m.setupHigh);
            m.hz = jnum(j, "hz", m.hz);
            m.solid = jbool(j, "solid", m.solid);
            m.holes = (int)jnum(j, "holes", m.holes);
            m.saturatedLow = jbool(j, "saturatedLow", m.saturatedLow);
            m.saturatedHigh = jbool(j, "saturatedHigh", m.saturatedHigh);
            m.splitWindow = jbool(j, "splitWindow", m.splitWindow);
            m.splitShift = (int)jnum(j, "splitShift", m.splitShift);
            m.splitChecked = jbool(j, "splitChecked", m.splitChecked);
            m.x = (float)jreal(j, "x", m.x);
            m.y = (float)jreal(j, "y", m.y);
            m.dependent = (float)jreal(j, "dependent", m.dependent);
            m.dependentMin = (float)jreal(j, "dependentMin", m.dependentMin);
            m.dependentMax = (float)jreal(j, "dependentMax", m.dependentMax);
            m.dependentCoverage =
                (float)jreal(j, "dependentCoverage", m.dependentCoverage);
            m.suggestion = (float)jreal(j, "suggestion", m.suggestion);
            m.suggestAlignments = (int)jnum(j, "suggestAlignments", m.suggestAlignments);
            m.suggestCoverage = (float)jreal(j, "suggestCoverage", m.suggestCoverage);
            m.suggestAtLeast = jbool(j, "suggestAtLeast", m.suggestAtLeast);
            m.manual = jbool(j, "manual", m.manual);
            m.hadAuto = jbool(j, "hadAuto", m.hadAuto);
            m.steered = jbool(j, "steered", m.steered);
            m.steerSaved = (int)jnum(j, "steerSaved", m.steerSaved);
            if (auto const& hits = j["hits"]; hits.isArray() && hits.size() == 6) {
                auto const at = [&](size_t k, int64_t top) {
                    return std::clamp<int64_t>(hits[k].as<int64_t>().unwrapOr(0), 0, top);
                };
                for (size_t k = 0; k < 2; k++)
                    m.hits[k] = {(int32_t)at(k * 3, INT32_MAX), (int)at(k * 3 + 1, gucci::visual::Hit::kWhole),
                                 (uint32_t)at(k * 3 + 2, UINT32_MAX - 1)};
                m.hitsKnown = true;
            }
            m.autoWindow = (int)jnum(j, "autoWindow", m.autoWindow);
            m.autoSubframe = (float)jreal(j, "autoSubframe", m.autoSubframe);
            m.autoCbf = jbool(j, "autoCbf", m.autoCbf);
            anyWide |= j.contains("wide");
            anyP2 |= m.player2;
            out.marks.push_back(m);
        }
        if (!out.marks.empty() && !anyWide && anyP2) out.olderP2Count = true;
    }

    auto const& messages = root["messages"];
    if (messages.isArray()) {
        for (size_t i = 0; i < messages.size(); i++) {
            auto const& j = messages[i];
            if (!j.isObject()) continue;
            StoredMessage m;
            m.text = jstr(j, "text", m.text);
            m.startIndex = (int)jnum(j, "startIndex", m.startIndex);
            m.span = (int)jnum(j, "span", m.span);
            m.scale = (float)jreal(j, "scale", m.scale);
            m.offsetY = (float)jreal(j, "offsetY", m.offsetY);
            m.enabled = jbool(j, "enabled", m.enabled);
            out.messages.push_back(m);
        }
    }

    return true;
}

}  // namespace fwstore

bool FrameWindowAnalyzer::saveResults(std::filesystem::path const& path) const {
    if (m_running) {
        // GucciBot (2026-11-15): never the windows of a run whose capture
        // died (pinned to the search distance), and otherwise what the run
        // would leave if it stopped now.
        if (m_captureNoclip) return false;
        std::vector<FrameWindowMark> marks;
        std::vector<FrameWindowMessage> messages;
        uint32_t recountFrom = UINT32_MAX;
        int keptMeasured = 0, keptSkipped = 0;
        this->runSnapshot(marks, messages, recountFrom, &keptMeasured, &keptSkipped);
        // (The older windows this snapshot keeps, as finish() counts them,
        // a Continue's too.)
        int const prevMeasured = keptMeasured;
        int const prevSkipped = keptSkipped;
        int const prevDesynced = m_resume ? m_resumePrevDesynced : 0;
        return this->writeResults(path, marks, messages, recountFrom, m_measured + prevMeasured,
                                  m_skipped + prevSkipped, m_desynced + prevDesynced);
    }
    return this->writeResults(path, m_results, m_messages, m_recountFrom, m_measured, m_skipped, m_desynced);
}

bool FrameWindowAnalyzer::writeResults(std::filesystem::path const& path,
                                       std::vector<FrameWindowMark> const& marks,
                                       std::vector<FrameWindowMessage> const& messages,
                                       uint32_t recountFrom, int measured, int skipped,
                                       int desynced) const {
    fwstore::StoredResults out;
    out.tps = m_resultsTps > 0.0 ? m_resultsTps : 240.0;
    out.measured = measured;
    out.skipped = skipped;
    out.desynced = desynced;
    out.recountFrom = recountFrom;
    out.olderP2Count = m_olderP2Count;
    out.gdIgnoreDamage = m_gdIgnoreDamage;

    if (auto* pl = PlayLayer::get(); pl && pl->m_level)
        out.level = pl->m_level->m_levelName;
    else
        out.level = m_runLevelName;  // stopped by leaving the level: the one it ran in
    out.replay = Bot::get()->replaySystem().m_replayName;

    out.marks.reserve(marks.size());
    for (auto const& mk : marks) {
        out.marks.push_back({mk.frame, mk.window, mk.low, mk.high,
                             mk.clampedByNeighbour, mk.unbounded, mk.wide,
                             mk.subframe,
                             mk.hidden, mk.player2, mk.release, mk.desynced,
                             mk.percent, mk.cbf, mk.bufferAssisted,
                             mk.setupGroup, mk.gamemode, mk.setupLow,
                             mk.setupHigh, mk.hz, mk.solid, mk.holes,
                             mk.saturatedLow, mk.saturatedHigh,
                             mk.splitWindow, mk.splitShift, mk.splitChecked,
                             mk.position.x, mk.position.y, mk.dependent,
                             mk.dependentMin, mk.dependentMax,
                             mk.dependentCoverage, mk.suggestion,
                             mk.suggestAlignments, mk.suggestCoverage,
                             mk.suggestAtLeast, mk.manual,
                             mk.hadAuto, mk.autoWindow, mk.autoSubframe,
                             mk.autoCbf});
        out.marks.back().steered = mk.steered;
        out.marks.back().steerSaved = mk.steerSaved;
        std::copy(mk.hits, mk.hits + 2, out.marks.back().hits);
        out.marks.back().hitsKnown = mk.hitsKnown;
    }

    out.messages.reserve(messages.size());
    for (auto const& m : messages)
        out.messages.push_back({m.text, m.startIndex, m.span, m.scale,
                                m.offsetY, m.enabled});

    if (auto const& meter = gucci::visual::Meter::get(); meter.fits() && !meter.playing()) out.seen = meter.kept();

    auto const serialized = fwstore::toJson(out);
    if (serialized.empty()) return false;

    std::error_code ec;
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path(), ec);

    // GucciBot (2026-11-15): written whole to a temporary file, pushed out to
    // the disk (not just to the system's cache: a PC that loses power right
    // after a rename could otherwise come back with the new name on an empty
    // file), then put in place. A game that closes or a PC that loses power
    // mid-write leaves the file as it was. (The file is written every two
    // minutes while a run counts now: GucciEngine::keepRunningWindows.)
    auto tmp = path;
    tmp += ".tmp";
    {
#ifdef _WIN32
        FILE* f = _wfopen(tmp.c_str(), L"wb");
#else
        FILE* f = std::fopen(tmp.c_str(), "wb");
#endif
        if (!f) return false;
        bool good = std::fwrite(serialized.data(), 1, serialized.size(), f) == serialized.size() &&
                    std::fflush(f) == 0;
#ifdef _WIN32
        good = good && _commit(_fileno(f)) == 0;
#else
        good = good && fsync(fileno(f)) == 0;
#endif
        good = std::fclose(f) == 0 && good;
        if (!good) {
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        // A rename refused (the file held open elsewhere): copied over instead.
        std::error_code copyEc;
        bool const copied = std::filesystem::copy_file(
            tmp, path, std::filesystem::copy_options::overwrite_existing, copyEc);
        std::filesystem::remove(tmp, copyEc);
        return copied;
    }
    return true;
}

bool FrameWindowAnalyzer::loadResults(std::filesystem::path const& path) {
    std::ifstream fd(path);
    if (!fd) return false;

    std::string data((std::istreambuf_iterator<char>(fd)),
                     std::istreambuf_iterator<char>());

    fwstore::StoredResults in;
    if (!fwstore::fromJson(data, in)) return false;

    m_results.clear();
    m_results.reserve(in.marks.size());
    for (auto const& sm : in.marks) {
        FrameWindowMark mk;
        mk.frame = sm.frame;
        mk.window = sm.window;
        mk.low = sm.low;
        mk.high = sm.high;
        mk.clampedByNeighbour = sm.clampedByNeighbour;
        mk.unbounded = sm.unbounded;
        mk.wide = sm.wide;
        mk.subframe = sm.subframe;
        mk.hidden = sm.hidden;
        mk.player2 = sm.player2;
        mk.release = sm.release;
        mk.desynced = sm.desynced;
        mk.percent = sm.percent;
        mk.cbf = sm.cbf;
        mk.bufferAssisted = sm.bufferAssisted;
        mk.solid = sm.solid;
        mk.holes = sm.holes;
        mk.saturatedLow = sm.saturatedLow;
        mk.saturatedHigh = sm.saturatedHigh;
        mk.splitWindow = sm.splitWindow;
        mk.splitShift = sm.splitShift;
        mk.splitChecked = sm.splitChecked;
        mk.setupGroup = sm.setupGroup;
        mk.gamemode = sm.gamemode;
        mk.setupLow = sm.setupLow;
        mk.setupHigh = sm.setupHigh;
        mk.hz = sm.hz;
        mk.position = CCPoint{sm.x, sm.y};
        mk.dependent = sm.dependent;
        mk.dependentMin = sm.dependentMin;
        mk.dependentMax = sm.dependentMax;
        mk.dependentCoverage = sm.dependentCoverage;
        mk.suggestion = sm.suggestion;
        mk.suggestAlignments = sm.suggestAlignments;
        mk.suggestCoverage = sm.suggestCoverage;
        mk.suggestAtLeast = sm.suggestAtLeast;
        mk.manual = sm.manual;
        mk.hadAuto = sm.hadAuto;
        mk.autoWindow = sm.autoWindow;
        mk.autoSubframe = sm.autoSubframe;
        mk.autoCbf = sm.autoCbf;
        mk.steered = sm.steered;
        mk.steerSaved = sm.steerSaved;
        std::copy(sm.hits, sm.hits + 2, mk.hits);
        mk.hitsKnown = sm.hitsKnown;
        m_results.push_back(mk);
    }

    m_messages.clear();
    m_messages.reserve(in.messages.size());
    for (auto const& sm : in.messages)
        m_messages.push_back({sm.text, sm.startIndex, sm.span, sm.scale,
                              sm.offsetY, sm.enabled});

    lstar::Solver::get()->markDirty();
    m_measured = in.measured;
    m_skipped = in.skipped;
    m_desynced = in.desynced;
    m_resultsTps = in.tps > 0.0 ? in.tps : 240.0;
    m_recountFrom = in.recountFrom;
    m_olderP2Count = in.olderP2Count;
    m_gdIgnoreDamage = in.gdIgnoreDamage;
    gucci::visual::Meter::get().restore(std::move(in.seen));
    m_generation++;
    this->resetDisplay();
    return true;
}

std::string FrameWindowAnalyzer::decorate(FrameWindowMark const& mk,
                                          std::string text) const {
    if (!m_markSetupVarying->inner()) return text;
    if (mk.setupGroup) return text + "~";
    if (this->setupVarying(mk)) return text + "^";
    return text;
}

std::string FrameWindowAnalyzer::formatSubframe(float frames) const {
    int const places = std::clamp(m_subframeDecimals->inner(), 0, 4);
    return fmt::format("{:.{}f}", frames, places);
}

void FrameWindowAnalyzer::refreshTiming(PlayLayer* pl) {
    FrameWindowMark const* mk = nullptr;
    if (m_timingMark >= 0 && m_timingMark < static_cast<int>(m_results.size()))
        mk = &m_results[m_timingMark];
    this->updateTiming(pl, mk);
}

void FrameWindowAnalyzer::updateTiming(PlayLayer* pl,
                                       FrameWindowMark const* mk) {
    auto* msNode = pl->m_uiLayer->getChildByID("framewindow-timing"_spr);
    auto* cbfNode = pl->m_uiLayer->getChildByID("framewindow-cbf"_spr);
    auto* rangeNode = pl->m_uiLayer->getChildByID("framewindow-setup"_spr);
    auto* hzNode = pl->m_uiLayer->getChildByID("framewindow-hz"_spr);

    float const frames =
        !mk ? 0.f
            : (mk->subframe > 0.f ? mk->subframe
                                  : static_cast<float>(mk->window));
    double const tps = m_resultsTps > 0.0 ? m_resultsTps : 240.0;
    double const ms = static_cast<double>(frames) / tps * 1000.0;
    int const places = std::clamp(m_subframeDecimals->inner(), 0, 4);

    int const hzValue =
        frames > 0.f ? static_cast<int>(std::llround(tps / frames)) : 0;

    bool const cbfReadout =
        mk && mk->cbf && mk->subframe > 0.f && m_cbfWholeMarkers->inner() &&
        mk->subframe <= static_cast<float>(
                            std::max(0, m_cbfReadoutThreshold->inner()));
    bool const msReadout = mk && m_showTiming->inner();

    bool const rangeReadout = mk && m_showSetupRange->inner() &&
                              mk->setupHigh > 0 &&
                              mk->setupLow != mk->setupHigh;

    // GucciBot (2026-10-23): a count that stopped at Max Window is a floor,
    // so its ms gets a + and its Hz, which would be a ceiling, isn't shown.
    bool const wide = mk && mk->wide && !mk->manual;

    bool const hzReadout = mk && m_showHzReadout->inner() && hzValue > 0 &&
                           !wide && (cbfReadout || msReadout || rangeReadout);

    if (!hzReadout && hzNode) {
        hzNode->removeFromParent();
        hzNode = nullptr;
    }
    if (!rangeReadout && rangeNode) {
        rangeNode->removeFromParent();
        rangeNode = nullptr;
    }
    if (!cbfReadout && cbfNode) {
        cbfNode->removeFromParent();
        cbfNode = nullptr;
    }
    if (!msReadout && msNode) {
        msNode->removeFromParent();
        msNode = nullptr;
    }
    if (!mk || (!cbfReadout && !msReadout && !rangeReadout)) return;

    auto const lift = [](float v) {
        return static_cast<GLubyte>(
            std::clamp(v + (1.f - v) * 0.10f, 0.f, 1.f) * 255.f);
    };
    auto const tint = [&](FrameWindowTier const* t) {
        return t ? ccColor3B{lift(t->color[0]), lift(t->color[1]),
                             lift(t->color[2])}
                 : ccColor3B{255, 255, 255};
    };

    ccColor3B const colour = tint(this->displayTierFor(*mk));
    ccColor3B const fineColour =
        mk->subframe > 0.f
            ? tint(gucci::defaultlook::on()
                       ? gucci::defaultlook::bandFor(static_cast<int>(std::floor(mk->subframe)))
                       : this->tierForFrames(mk->subframe))
            : colour;

    auto const win = CCDirector::get()->getWinSize();

    auto place = [&](CCNode* existing, std::string const& id,
                     std::string const& text, float top, float scale,
                     ccColor3B tint) -> CCLabelBMFont* {
        auto* label = typeinfo_cast<CCLabelBMFont*>(existing);
        if (!label) {
            label = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
            label->setID(id);
            label->setAnchorPoint({1.f, 1.f});
            pl->m_uiLayer->addChild(label, 9999);
        } else {
            label->setString(text.c_str());
        }
        label->setScale(scale);
        label->setPosition({win.width - 8.f, top});
        label->setColor(tint);
        return label;
    };

    float top = win.height - 8.f;

    CCLabelBMFont* cbfLabel = nullptr;
    if (cbfReadout) {
        cbfLabel = place(
            cbfNode, "framewindow-cbf"_spr,
            fmt::format("({}) w/ CBF",
                        this->decorate(
                            *mk, this->formatSubframe(mk->subframe))),
            top, 0.6f, fineColour);
        top -= cbfLabel->getScaledContentSize().height + 4.f;
    }

    CCLabelBMFont* rangeLabel = nullptr;
    if (rangeReadout) {
        rangeLabel = place(rangeNode, "framewindow-setup"_spr,
                           fmt::format("Can be from {} to {}", mk->setupLow,
                                       mk->setupHigh),
                           top, 0.6f, colour);
        top -= rangeLabel->getScaledContentSize().height + 4.f;
    }

    CCLabelBMFont* msLabel = nullptr;
    if (msReadout) {
        msLabel = place(msNode, "framewindow-timing"_spr,
                        fmt::format("{:.{}f}{} ms", ms, places, wide ? "+" : ""),
                        top, 0.6f, fineColour);
        top -= msLabel->getScaledContentSize().height + 3.f;
    }

    CCLabelBMFont* hzLabel = nullptr;
    if (hzReadout)
        hzLabel = place(hzNode, "framewindow-hz"_spr,
                        fmt::format("{} Hz", hzValue), top, 0.45f,
                        ccColor3B{255, 255, 255});

    if (m_timingMark == m_timingShown) return;
    m_timingShown = m_timingMark;

    float gap = 1.f;
    for (size_t i = static_cast<size_t>(m_timingMark) + 1;
         i < m_results.size(); i++) {
        auto const& next = m_results[i];
        if (next.unbounded || next.hidden) continue;
        if (next.desynced && !m_showDesynced->inner()) continue;
        if (!next.desynced && !this->displayTierFor(next)) continue;
        gap = static_cast<float>(next.frame - mk->frame) /
              static_cast<float>(tps);
        break;
    }
    gap = std::clamp(gap, 0.2f, 3.f);

    for (CCLabelBMFont* label : {cbfLabel, rangeLabel, msLabel, hzLabel}) {
        if (!label) continue;
        label->stopAllActions();
        label->setOpacity(255);
        label->runAction(CCSequence::create(CCDelayTime::create(gap * 0.15f),
                                            CCFadeOut::create(gap * 0.85f),
                                            nullptr));
    }
}

std::string FrameWindowAnalyzer::describe() const {
    auto const& fws = SLSettings::get()->frameWindow;

    lstar::Settings plain;
    plain.m_tps = this->resultsTps();
    plain.m_respawnSeconds = fws.lstarRespawn;
    plain.m_targetSeconds = fws.lstarTarget;

    lstar::Settings nerve = plain;
    nerve.m_nerve = fws.lstarNerve;
    nerve.m_useNerve = true;

    auto const whole = this->precisionInputs(false);
    auto const cbf = this->precisionInputs(true);

    std::vector<FrameWindowTier> bands;
    for (auto const& t : fws.tiers)
        if (t.showInHud) bands.push_back(t);
    std::sort(bands.begin(), bands.end(), [](auto const& a, auto const& b) {
        return a.minWindow < b.minWindow;
    });

    int top = 1;
    for (auto const& b : bands)
        top = std::max(top, static_cast<int>(std::ceil(b.maxWindow)));

    std::vector<int> individual(top + 1, 0);
    int individualOver = 0;
    for (auto const& in : whole) {
        if (in.m_ignored) continue;
        int const w = (int)in.m_frames;
        if (w > top)
            individualOver++;
        else
            individual[w]++;
    }

    std::vector<int> grouped(bands.size(), 0);
    std::vector<double> spread(top, 0.0);
    double spreadOver = 0.0;
    for (auto const& in : cbf) {
        if (in.m_ignored) continue;

        int const lo = (int)std::floor(in.m_frames);
        double const frac = in.m_frames - lo;
        auto const add = [&](int k, double v) {
            if (k < top)
                spread[k] += v;
            else
                spreadOver += v;
        };
        add(lo, 1.0 - frac);
        if (frac > 0.0) add(lo + 1, frac);

        // GucciBot (2026-10-23): a band with decimal edges takes the sub-tick
        // value itself; whole bands still take it floored. GucciBot
        // (2026-11-23): picked as the markers, the legend and Share my
        // windows pick it (tierForValue over every band, then only a band
        // that's shown), so a value between two bands counts in the band
        // below here too (Nigel's D13), and the counts are theirs.
        if (auto const* tier = this->tierForValue(lo, in.m_frames); tier && tier->showInHud) {
            for (size_t b = 0; b < bands.size(); b++) {
                if (bands[b].id == tier->id) {
                    grouped[b]++;
                    break;
                }
            }
        }
    }

    double const target = fws.lstarTarget > 0.0 ? fws.lstarTarget : 86400.0;
    std::string duration;
    if (std::fmod(target, 3600.0) == 0.0)
        duration = fmt::format("{:g} {}", target / 3600.0,
                               target == 3600.0 ? "hour" : "hours");
    else if (std::fmod(target, 60.0) == 0.0)
        duration = fmt::format("{:g} minutes", target / 60.0);
    else
        duration = fmt::format("{:g} seconds", target);

    auto const precision = [&](std::vector<lstar::Input> const& in) {
        return fmt::format(
            "{:.2f} \xCF\x83/s\n{:.2f} \xCF\x83/s (Nerve Inflated)\n",
            lstar::solve(in, plain), lstar::solve(in, nerve));
    };

    std::string out = fmt::format(
        "Precision required to complete the level from 0% with an expected "
        "completion time of {}.\n\n",
        duration);
    out += precision(whole);
    out += "\nCBF:\n\n";
    out += precision(cbf);

    out += "\nIndividual Frame Windows:\n";
    for (int k = 1; k <= top; k++)
        out += fmt::format("{}: {}\n", k, individual[k]);
    if (individualOver > 0)
        out += fmt::format("{}+: {}\n", top + 1, individualOver);

    out += "\nGrouped CBF Windows:\n\n";
    for (size_t b = 0; b < bands.size(); b++) {
        auto const& t = bands[b];
        std::string const name =
            !t.text.empty() ? t.text
            : t.minWindow == t.maxWindow
                ? fmt::format("{:g}", t.minWindow)
                : fmt::format("{:g}-{:g}", t.minWindow, t.maxWindow);
        out += fmt::format("{}: {}\n", name, grouped[b]);
    }

    out += "\nProbabilistic Frame Windows:\n\n";
    for (int k = 0; k < top; k++)
        out += fmt::format("{}: {:.2f}\n", k, spread[k]);
    if (spreadOver >= 0.005)
        out += fmt::format("{}+: {:.2f}\n", top, spreadOver);

    // GucciBot (2026-11-10): Ship Steering, only when it widened something.
    int steered = 0;
    for (auto const& mk : m_results)
        if (mk.steered && !mk.manual) steered++;
    if (steered > 0)
        out += fmt::format("\nShip steering: {} ship input{} counted wider because taps got them back to the "
                           "macro's inputs and they survived the next click\n",
                           steered, steered == 1 ? "" : "s");

    if (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

std::vector<lstar::Input> FrameWindowAnalyzer::precisionInputs(
    bool cbf, bool every) const {
    std::vector<uint32_t> presses;
    for (auto const& a : Bot::get()->replaySystem().m_actionAtom.m_actions) {
        if (a.m_holding && isMeasurableInput(a))
            presses.push_back(static_cast<uint32_t>(a.m_frame));
    }
    std::sort(presses.begin(), presses.end());

    std::vector<lstar::Input> out;
    out.reserve(m_results.size());

    for (size_t i = 0; i < m_results.size(); i++) {
        auto const& mk = m_results[i];

        lstar::Input in;
        in.m_frame = mk.frame;
        // For the total, whole frames where the defaults have no sub-tick count.
        static int const s_fine = FrameWindowSettings{}.cbfReadoutThreshold;
        bool const whole = every && !mk.manual && mk.window > s_fine;
        in.m_frames = cbf && mk.subframe > 0.f && !whole ? mk.subframe : mk.window;
        if (mk.dependent > 0.f)
            in.m_frames = cbf ? static_cast<double>(mk.dependent)
                              : std::max(1.0, std::floor(
                                                  static_cast<double>(
                                                      mk.dependent)));
        // A click that's only this tight with the input before it exactly where
        // the macro has it: what it is for anyone else (the suggestion).
        if (every && !mk.manual && in.m_frames > 0.0)
            in.m_frames = std::max(in.m_frames, static_cast<double>(mk.suggestion));
        // The earlier side of a click right after another ends there for good.
        if (every && !mk.manual && in.m_frames > 0.0)
            in.m_frames = gucci::visual::countedFrames(
                {in.m_frames, mk.low, mk.high,
                 mk.saturatedLow && !mk.clampedByNeighbour, mk.saturatedHigh,
                 mk.wide},
                m_resultsTps);
        in.m_ignored = mk.desynced || in.m_frames <= 0.0 ||
                       (!every && (mk.hidden || !this->visibleTierFor(mk)));
        in.m_input =
            presses.empty()
                ? static_cast<uint32_t>(i + 1)
                : static_cast<uint32_t>(std::max<ptrdiff_t>(
                      1, std::upper_bound(presses.begin(), presses.end(),
                                          mk.frame) -
                             presses.begin()));
        out.push_back(in);
    }
    return out;
}

void FrameWindowAnalyzer::resetDisplay() {
    this->dropMarkers();
    m_lastFrame = 0;
    m_haveLastFrame = false;
    m_lastSpawn1P = -1;
    m_lastSpawn2P = -1;
    m_messageSpawned.assign(m_messages.size(), 0);
    m_hudCounts.clear();
    m_timingMark = -1;
    m_timingShown = -1;
    m_hudBuiltGeneration = UINT32_MAX;
    FrameWindowSound::stopAll();
}

cocos2d::CCNode* FrameWindowAnalyzer::markerContainer(PlayLayer* pl) {
    if (!pl || !pl->m_uiLayer) return nullptr;

    auto* container = pl->m_uiLayer->getChildByID("framewindow-markers"_spr);
    if (!container) {
        container = cocos2d::CCNode::create();
        container->setID("framewindow-markers"_spr);
        container->setZOrder(9998);
        pl->m_uiLayer->addChild(container);
    }
    return container;
}

// A band image's file: as given when absolute, else the config folder, then
// the resources -- the band sound's rule. Empty when it isn't there.
// GucciBot (2026-11-29): and empty for a network or device path, whatever
// saved.json says, before any path is made (FrameWindowSound::play says why);
// for a name that isn't a picture's, a png or jpg (bandpath::ofKind, as the
// band editor's picker takes); and for a file that isn't one of 1 byte to
// 32 MB (bandpath::openable: its size is asked for, nothing is read). Found
// by an independent review: a settings text could make the mod's own 106 MB
// avcodec-62.dll a band's picture, which cocos read whole at every marker.
// GucciBot (2026-11-29): and the file as the file system spells it
// (bandpath::onDisk), found once per path (s_bandPictureOnDisk), so a file
// named in another case (on Windows and macOS) is one picture to cocos's
// texture cache, which goes by the path it's given, not one per spelling.
static std::unordered_map<std::string, std::string> s_bandPictureOnDisk;

static std::string bandImageFile(std::string const& path) {
    if (gucci::bandpath::networkOrDevice(path) || !gucci::bandpath::ofKind(path, gucci::bandpath::Kind::Picture))
        return {};
    std::filesystem::path p(std::u8string(path.begin(), path.end()));
    std::error_code ec;
    if (!p.is_absolute()) {
        auto const inConfig = gucci::stdPath(Mod::get()->getConfigDir()) / p;
        p = std::filesystem::exists(inConfig, ec) ? inConfig : gucci::stdPath(Mod::get()->getResourcesDir()) / p;
    }
    std::string const made = gucci::pathToString(p);
    if (auto it = s_bandPictureOnDisk.find(made); it != s_bandPictureOnDisk.end())
        return it->second;
    if (!gucci::bandpath::openable(p))
        return {};
    std::string file = gucci::pathToString(gucci::bandpath::onDisk(p));
    s_bandPictureOnDisk.emplace(made, file);
    return file;
}

// GucciBot (2026-11-29): the band pictures cocos couldn't load this session.
// It keeps only a picture that loads, and reads the whole file again each
// time one doesn't, so a file that isn't a picture would be read for every
// marker of its band (and the redraw puts back up to 4 seconds of them).
static std::unordered_set<std::string> s_badBandPictures;

// GucciBot: GD's "the level is flipping" flag, under the name newer bindings
// give it or the older one this build may have (the CI and local bindings
// differ).
namespace {
template <class S> auto flippingOf(S const& gs, int) -> decltype(gs.m_isFlipping) { return gs.m_isFlipping; }
template <class S> bool flippingOf(S const& gs, long) { return gs.m_unkBool12; }
template <class S> auto flipProgressOf(S const& gs, int) -> decltype(gs.m_levelFlipProgress) { return gs.m_levelFlipProgress; }
template <class S> float flipProgressOf(S const& gs, long) { return gs.m_levelFlipping; }
template <class S> auto secondHalfOf(S const& gs, int) -> decltype(gs.m_inSecondHalfOfFlipAnimation) {
    return gs.m_inSecondHalfOfFlipAnimation;
}
template <class S> bool secondHalfOf(S const& gs, long) { return gs.m_unkBool11; }
}  // namespace

// GucciBot (2026-11-16): a marker's shape, drawn into `dn` in `color`: one
// of Juice's shapes, a Filled circle, or anticroom's plain ring (two passes,
// so it reads on a bright background and a dark one; Ring thickness sets the
// colored line, the dark edge 2 wider). `style` is empty for the plain ring
// of a mark with no band. The pulse color redraws through this as it fades.
static void drawMarkerShape(CCDrawNode* dn, float radius, std::optional<gbshape::Style> const& style,
                            float line, ccColor4F color) {
    float const a = color.a;
    ccColor4F const pre{color.r * a, color.g * a, color.b * a, a};
    if (style && (style->shape != gbshape::Shape::Circle || style->fill == gbshape::Fill::Normal)) {
        gbshape::draw(dn, {0.f, 0.f}, radius, pre, *style);
        return;
    }
    CCPoint verts[64];
    for (int i = 0; i < 64; i++) {
        float const angle = static_cast<float>(i) * 6.2831853f / 64.f;
        verts[i] = CCPoint{radius * std::cos(angle), radius * std::sin(angle)};
    }
    dn->drawPolygon(verts, 64, {0.f, 0.f, 0.f, 0.f}, line + 2.f, {0.f, 0.f, 0.f, a});
    dn->drawPolygon(verts, 64, {0.f, 0.f, 0.f, 0.f}, line, pre);
}

namespace {
// GucciBot (2026-11-16): the pulse color's fade, from one color to another
// over the action's time, handed to `paint` each frame (a label or a picture
// takes it as its color; a drawn shape is drawn again in it).
class PulseTint : public CCActionInterval {
public:
    static PulseTint* create(float seconds, ccColor4F from, ccColor4F to,
                             std::function<void(ccColor4F)> paint) {
        auto* ret = new PulseTint();
        if (ret->initWithDuration(seconds)) {
            ret->m_from = from;
            ret->m_to = to;
            ret->m_paint = std::move(paint);
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
    void update(float t) override {
        float const k = std::clamp(t, 0.f, 1.f);
        if (m_paint)
            m_paint({m_from.r + (m_to.r - m_from.r) * k, m_from.g + (m_to.g - m_from.g) * k,
                     m_from.b + (m_to.b - m_from.b) * k, m_from.a + (m_to.a - m_from.a) * k});
    }

private:
    ccColor4F m_from{};
    ccColor4F m_to{};
    std::function<void(ccColor4F)> m_paint;
};
}  // namespace

void FrameWindowAnalyzer::spawnMarker(PlayLayer* pl, FrameWindowMark const& mk,
                                      FrameWindowTier const* tier, bool redraw) {
    auto* container = this->markerContainer(pl);
    if (!container) return;

    ccColor4F color{1.f, 1.f, 1.f, 1.f};

    bool const wholeOnly = mk.cbf && m_cbfWholeMarkers->inner();

    // GucciBot (2026-10-23): N+ for a count that stopped at Max Window.
    std::string text;
    if (mk.dependent > 0.f && !mk.desynced)
        text = "~" + this->formatSubframe(mk.dependent);
    else if (mk.subframe > 0.f && !wholeOnly)
        text = this->formatSubframe(mk.subframe);
    else if (mk.desynced)
        text = "?";
    else
        text = formatWindow(mk.window) + (mk.wide && !mk.manual ? "+" : "");

    if (!mk.desynced) text = this->decorate(mk, std::move(text));

    if (tier) {
        color = {tier->color[0], tier->color[1], tier->color[2],
                 tier->color[3]};
        if (!tier->text.empty())
            text = mk.desynced ? tier->text
                               : this->decorate(mk, tier->text);
    } else {
        auto const c = colorForWindow(this->displayWindow(mk));
        color = {c.r / 255.f, c.g / 255.f, c.b / 255.f, 1.f};
    }

    if (mk.desynced) color = {0.51f, 0.51f, 0.51f, 0.6f};

    // Circle skin sizes the ring by how tight the window is, so a 2-frame
    // click is visibly smaller than a 12-frame one. Off by default, in which
    // case every marker is the one configured size.
    auto const& fwcfg = SLSettings::get()->frameWindow;
    float radius = std::max(1.f, m_markerRadius->inner());
    if (fwcfg.circleSkin && !gucci::defaultlook::on()) {
        int const w = std::max(0, this->displayWindow(mk));
        radius = std::clamp(fwcfg.circleSkinDotRadius +
                                static_cast<float>(w) * fwcfg.circleSkinRadiusPerFrame,
                            1.f,
                            std::max(1.f, fwcfg.circleSkinMaxRadius));
    }

    // anticroom's structure: the marker is built by a lambda so the same one
    // can be placed twice -- at the player, and at the dual-mode twin. The
    // shape inside is ours (Juice's shapes and the circle skin).
    auto const place = [&](CCPoint at) {
        auto* node = CCNode::create();
        node->setPosition(at);
        node->setZOrder(9999);

        // A band's own picture, in place of the shape, sized to the marker.
        // One that doesn't load falls back to the shape, and isn't tried
        // again this session (s_badBandPictures).
        CCNode* shapeNode = nullptr;
        if (tier && !tier->imagePath.empty()) {
            if (auto const file = bandImageFile(tier->imagePath);
                !file.empty() && !s_badBandPictures.contains(file)) {
                if (auto* sprite = CCSprite::create(file.c_str())) {
                    auto const size = sprite->getContentSize();
                    float const longest = std::max(size.width, size.height);
                    if (longest > 0.f)
                        sprite->setScale(2.f * radius * tier->style.sizeScale / longest);
                    sprite->setOpacity(static_cast<GLubyte>(color.a * 255));
                    node->addChild(sprite);
                    shapeNode = sprite;
                } else {
                    s_badBandPictures.insert(file);
                }
            }
        }

        // A band can carry one of Juice's shapes. Without one this is the plain
        // ring anticroom draws (drawMarkerShape), two passes so the marker
        // reads against a bright background as well as a dark one. Ring
        // thickness (2026-11-16) sets its line; 2 is the one it always had,
        // 5 the most (fw_settings_store.cpp, Nigel's D11).
        std::optional<gbshape::Style> const style =
            tier ? std::optional<gbshape::Style>(tier->style) : std::nullopt;
        float const line = std::clamp(fwcfg.ringWidth, 0.5f, 5.f);
        CCDrawNode* circle = nullptr;
        if (!shapeNode) {
            // (a picture, when there is one, stands in for it)
            circle = CCDrawNode::create();
            drawMarkerShape(circle, radius, style, line, color);
            node->addChild(circle);
            shapeNode = circle;
        }

        auto* label = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
        label->setAnchorPoint({1.f, 0.5f});
        label->setPosition({-(radius + 5.f), 0.f});
        label->setScale(std::max(0.05f, m_markerScale->inner()));
        label->setColor({static_cast<GLubyte>(color.r * 255),
                         static_cast<GLubyte>(color.g * 255),
                         static_cast<GLubyte>(color.b * 255)});
        label->setOpacity(static_cast<GLubyte>(color.a * 255));
        node->addChild(label);

        // The band's pulse as the marker appears: grow to the pulse size,
        // hold, settle back -- on the marker, the label or both. (Not when
        // it is put back after a redraw: it pulsed when it appeared.)
        if (tier && !mk.desynced && !redraw && (tier->pulseMarker || tier->pulseText)) {
            auto const pulse = [&](CCNode* n) {
                float const base = n->getScale();
                n->runAction(CCSequence::create(
                    CCEaseOut::create(CCScaleTo::create(tier->pulseIn, base * tier->pulseScale), 2.f),
                    CCDelayTime::create(tier->pulseHold),
                    CCEaseIn::create(CCScaleTo::create(tier->pulseOut, base), 2.f), nullptr));
            };
            if (tier->pulseMarker)
                pulse(shapeNode);
            if (tier->pulseText)
                pulse(label);

            // GucciBot (2026-11-16): the pulse color, on what pulses, with
            // the same timing: to the color, hold, back to the band's.
            if (tier->pulseTint) {
                ccColor4F const to{tier->pulseColor[0], tier->pulseColor[1],
                                   tier->pulseColor[2], color.a};
                auto const rgb = [](ccColor4F c) {
                    auto const b = [](float v) { return static_cast<GLubyte>(std::clamp(v, 0.f, 1.f) * 255.f); };
                    return ccColor3B{b(c.r), b(c.g), b(c.b)};
                };
                // `from` is what the node shows outside the pulse.
                auto const tint = [&](CCNode* n, ccColor4F from, std::function<void(ccColor4F)> paint) {
                    auto* in = PulseTint::create(tier->pulseIn, from, to, paint);
                    auto* out = PulseTint::create(tier->pulseOut, to, from, paint);
                    if (!in || !out) return;
                    n->runAction(CCSequence::create(in, CCDelayTime::create(tier->pulseHold), out, nullptr));
                };
                if (tier->pulseMarker) {
                    if (circle) {
                        tint(circle, color, [circle, radius, style, line](ccColor4F c) {
                            circle->clear();
                            drawMarkerShape(circle, radius, style, line, c);
                        });
                    } else if (auto* sprite = typeinfo_cast<CCSprite*>(shapeNode)) {
                        // A picture is multiplied by its color: white is as drawn.
                        tint(sprite, {1.f, 1.f, 1.f, color.a},
                             [sprite, rgb](ccColor4F c) { sprite->setColor(rgb(c)); });
                    }
                }
                if (tier->pulseText)
                    tint(label, color, [label, rgb](ccColor4F c) { label->setColor(rgb(c)); });
            }
        }

        container->addChild(node);
        this->trackMarker(node, at);
    };

    // GucciBot (2026-10-23, issue #27): the marker goes on the player the
    // input moves (movesPlayer2): in a 1-player level that is player 1 whatever
    // the flag, with the twin below on player 2 during a dual.
    bool const onP2 = movesPlayer2(pl, mk.player2);

    // GucciBot (issue #26): a mark whose position was never captured, or was
    // saved without one, stands at the level's origin - under the floor at the
    // start of the level and off the screen everywhere else, so the reporter
    // saw one marker "in the ground" and none anywhere they clicked. The trail
    // or the path the macro was played or recorded along knows where the
    // player was. (#27) So do they when the saved spot may be the other
    // player's: until 2026-10-23 the capture read the flag's player, so a
    // saved spot is surely this player's only where the flag says this player.
    CCPoint at = mk.position;
    bool const saved = at.x != 0.f || at.y != 0.f;
    char const* from = saved ? "saved" : "nowhere, not drawn";
    if (!saved || mk.player2 != onP2) {
        if (auto const spot = markerSpot(mk.frame, onP2)) {
            at = spot->at;
            from = spot->from;
        }
    }
    if (at.x != 0.f || at.y != 0.f) {
        place(at);
        // (A marker put back mid-flip would slide in from where the player
        // is now, not from where the click was.)
        if (!redraw) this->noteFlipMarker(pl, mk);
    }
    char const* twinFrom = "";
    auto const twin = this->dualTwin(pl, mk, &twinFrom);
    if (twin) place(*twin);

    // For checking #27 on the reporter's levels (TheCinnyBun, Helios,
    // TUAPEKA): every marker that isn't a plain saved spot on the flag's own
    // player -- a twin, a flag that isn't its player, a spot from elsewhere.
    if (twin || !saved || mk.player2 != onP2)
        FWLOG("[fw][marker] frame={} flag p{} -> marker on p{} at ({:.1f},{:.1f}) "
              "from {} (saved ({:.1f},{:.1f})); twin {}",
              mk.frame, mk.player2 ? 2 : 1, onP2 ? 2 : 1, at.x, at.y, from,
              mk.position.x, mk.position.y,
              twin ? fmt::format("on p2 at ({:.1f},{:.1f}) from {}", twin->x,
                                 twin->y, twinFrom)
                   : std::string("none"));
}

// GucciBot (2026-10-21, Nigel's tests -fh..-fk): a jump inside a mirror
// portal's flip. Through the flip GD draws the player away from where it is in
// the level, and the click's saved spot is where it was drawn: the marker
// came out on the player and stayed off the level for good. Nigel's rule (his
// "B"): it starts on the player and slides onto the spot in the level by the
// time the flip is over. The spot is the player's own position in the level
// now (m_position: the marker spawns on the click's tick), the start is where
// the player is drawn; cullOffscreen does the slide.
void FrameWindowAnalyzer::noteFlipMarker(PlayLayer* pl, FrameWindowMark const& mk) {
    if (m_markerNodes.empty() || !pl || !pl->m_objectLayer || !flippingOf(pl->m_gameState, 0)) return;
    // (2026-10-23, #27: the marker's own player, as spawnMarker picks it.)
    auto* player = movesPlayer2(pl, mk.player2) ? pl->m_player2 : pl->m_player1;
    if (!player) return;
    auto& entry = m_markerNodes.back();
    CCPoint const drawn = player->getPosition();
    CCPoint const real = player->m_position;
    auto const lt = pl->m_objectLayer->nodeToWorldTransform();
    entry.m_start = pl->m_objectLayer->convertToWorldSpace(drawn);
    entry.m_flipFrom = std::clamp((float)flipProgressOf(pl->m_gameState, 0), 0.f, 1.f);
    entry.m_flipIn = lt.a * lt.d - lt.b * lt.c >= 0.f;  // the layer swaps at the end: unflipped now is a flip in
    entry.m_world = real;
    geode::log::info("[FW] jump in a flip: frame {} at progress {:.3f}, drawn at ({:.1f}, {:.1f}), in the level at "
                     "({:.1f}, {:.1f}), saved ({:.1f}, {:.1f}), start on screen ({:.1f}, {:.1f})",
                     mk.frame, entry.m_flipFrom, drawn.x, drawn.y, real.x, real.y, mk.position.x, mk.position.y,
                     entry.m_start.x, entry.m_start.y);
}

// GucciBot (2026-10-23, issue #27; anticroom's antics-counter beta.5
// changelog: indicators on both players in normal duals). In a 1-player level
// a click moves both players while they are in a dual, so every mark there
// gets a twin on player 2 -- before, only one flagged player 1 did, and one
// stored as player 2 had its own marker on player 2 and no twin. Player 2's
// spot was the live trail alone, so turning Macro Buffing's trail off lost
// every twin; the macro path backs it up now (markerSpot). Neither has
// player 2 outside a dual, so a mark there has no twin.
std::optional<cocos2d::CCPoint> FrameWindowAnalyzer::dualTwin(
    PlayLayer* pl, FrameWindowMark const& mk, char const** from) const {
    if (!pl->m_levelSettings || pl->m_levelSettings->m_twoPlayerMode)
        return std::nullopt;

    auto const spot = markerSpot(mk.frame, true);
    if (!spot) return std::nullopt;
    if (from) *from = spot->from;
    return spot->at;
}

void FrameWindowAnalyzer::spawnMessages(PlayLayer* pl, uint32_t frame) {
    if (m_messages.empty() || m_results.empty()) return;

    if (m_messageSpawned.size() != m_messages.size())
        m_messageSpawned.assign(m_messages.size(), 0);

    auto* container = this->markerContainer(pl);
    if (!container) return;

    for (size_t mi = 0; mi < m_messages.size(); mi++) {
        auto const& msg = m_messages[mi];
        if (!msg.enabled || msg.text.empty()) continue;
        if (m_messageSpawned[mi]) continue;

        int const first =
            std::clamp(msg.startIndex, 0, static_cast<int>(m_results.size()) - 1);
        int const last = std::clamp(first + std::max(1, msg.span) - 1, first,
                                    static_cast<int>(m_results.size()) - 1);
        if (m_results[first].frame > frame) continue;

        m_messageSpawned[mi] = 1;

        auto const a = m_results[first].position;
        auto const b = m_results[last].position;
        cocos2d::CCPoint const mid{(a.x + b.x) * 0.5f,
                                   (a.y + b.y) * 0.5f + msg.offsetY};

        auto* node = cocos2d::CCNode::create();
        node->setPosition(mid);
        node->setZOrder(9999);

        float const scale = std::max(0.05f, msg.scale);
        float width = 0.f;
        std::vector<cocos2d::CCLabelBMFont*> parts;
        for (auto const& [runText, runColor] : parseColored(msg.text)) {
            auto* label =
                cocos2d::CCLabelBMFont::create(runText.c_str(), "bigFont.fnt");
            if (!label) continue;
            label->setAnchorPoint({0.f, 0.5f});
            label->setScale(scale);
            label->setColor(runColor);
            node->addChild(label);
            parts.push_back(label);
            width += label->getScaledContentSize().width;
        }

        float x = -width * 0.5f;
        for (auto* label : parts) {
            label->setPositionX(x);
            x += label->getScaledContentSize().width;
        }

        container->addChild(node);
        this->trackMarker(node, mid);
    }
}

void FrameWindowAnalyzer::trackMarker(cocos2d::CCNode* node,
                                      cocos2d::CCPoint world) {
    if (!node) return;
    node->retain();
    m_markerNodes.push_back({node, world});
}

void FrameWindowAnalyzer::dropMarkers() {
    for (auto& entry : m_markerNodes)
        if (entry.m_node) entry.m_node->release();
    m_markerNodes.clear();
}


void FrameWindowAnalyzer::cullOffscreen(PlayLayer* pl) {
    if (!pl || !pl->m_objectLayer) return;

    CCSize const winSize = CCDirector::get()->getWinSize();
    constexpr float margin = 300.f;
    // GucciBot: the zoom without a sign. Were a mirror to leave the object
    // layer with a negative x scale, getScale() is that x scale, and every
    // marker came out upside down as well as round.
    float const layerScale = std::fabs(pl->m_objectLayer->getScaleY());

    // GucciBot (2026-10-21, Nigel's tests -fh..-fj): how GD 2.2081 mirrors.
    // The level's object layer itself is flipped (x scale -1, camera flip -1),
    // so convertToWorldSpace has the markers right once a flip is over; the
    // signed scale above is what had turned them round. But the flip is a
    // 0.4-1.6 s animation, and through it the object layer stays as it was
    // (the -fj log: progress runs 0 -> 1 into a mirror, 1 -> 0 out of one,
    // eased, and the layer only swaps at the end - a mirror about the middle of
    // the screen, 40.7 -> 529.6 on a 570-wide screen). What turns is the
    // picture, past every layer the markers can see, so a jump in the flip got
    // its marker where the player would be unflipped. While GD flips, the
    // turn is put on the markers too: how far round the picture is, as a
    // card turning shows it (cos of the progress), over what the object layer
    // already has, about the middle of the screen. Not sure of the curve in
    // between (cos is a guess; the ends are exact): the log names the node GD
    // squeezes, once a flip.
    bool const flipping = flippingOf(pl->m_gameState, 0);
    float turn = 1.f;
    if (flipping) {
        float const p = std::clamp((float)flipProgressOf(pl->m_gameState, 0), 0.f, 1.f);
        auto const lt = pl->m_objectLayer->nodeToWorldTransform();
        float const layerSide = lt.a * lt.d - lt.b * lt.c < 0.f ? -1.f : 1.f;
        turn = std::cos(p * 3.14159265f) * layerSide;
        // Which node GD squeezes for the picture, once a flip, at about a
        // quarter of the way: its x scale against the guess above.
        static bool named = false;
        if (p < 0.05f || p > 0.95f) named = false;
        if (!named && p > 0.2f && p < 0.8f) {
            named = true;
            std::string found;
            if (auto* kids = pl->getChildren()) {
                for (auto* obj : CCArrayExt<CCNode*>(kids)) {
                    float const sx = obj->getScaleX();
                    if (std::fabs(std::fabs(sx) - 1.f) > 0.01f || obj->getRotationY() != 0.f || obj->getSkewY() != 0.f)
                        found += fmt::format(" [{} id '{}' x scale {:.3f} rotY {:.1f}]", typeid(*obj).name(),
                                             obj->getID(), sx, obj->getRotationY());
                }
            }
            geode::log::info("[FW] flip at progress {:.3f}: the guess turns markers by {:.3f}; play layer children "
                             "not at scale 1:{}",
                             p, turn, found.empty() ? std::string(" none") : found);
        }
    }
    float const mid = winSize.width * 0.5f;

    for (auto it = m_markerNodes.begin(); it != m_markerNodes.end();) {
        auto* node = it->m_node;
        if (!node || !node->getParent()) {
            if (node) node->release();
            it = m_markerNodes.erase(it);
            continue;
        }

        CCPoint screen =
            pl->m_objectLayer->convertToWorldSpace(it->m_world);
        screen.x = mid + (screen.x - mid) * turn;
        // A jump inside the flip: from the player onto its spot, done when
        // the flip is.
        if (it->m_flipFrom >= 0.f) {
            if (!flipping) {
                it->m_flipFrom = -1.f;
            } else {
                float const p = std::clamp((float)flipProgressOf(pl->m_gameState, 0), 0.f, 1.f);
                float const left = it->m_flipIn ? 1.f - it->m_flipFrom : it->m_flipFrom;
                float const gone = it->m_flipIn ? p - it->m_flipFrom : it->m_flipFrom - p;
                float const a = left > 1e-4f ? std::clamp(gone / left, 0.f, 1.f) : 1.f;
                screen = it->m_start + (screen - it->m_start) * a;
            }
        }
        // (A parent squeezed flat has no inverse: the marker keeps its spot.)
        auto const t = node->getParent()->nodeToWorldTransform();
        if (std::fabs(t.a * t.d - t.b * t.c) > 1e-6f)
            node->setPosition(node->getParent()->convertToNodeSpace(screen));
        node->setScaleX(layerScale * std::fabs(turn));
        node->setScaleY(layerScale);

        if (screen.x < -margin || screen.x > winSize.width + margin ||
            screen.y < -margin || screen.y > winSize.height + margin) {
            node->removeFromParent();
            node->release();
            it = m_markerNodes.erase(it);
            continue;
        }
        ++it;
    }
}

// GucciBot addition, not anticroom's: the L* readout in the corner of the
// level, in the form NaN actually publishes it -- two stacked lines, bottom
// left, percentage above the value. It also owns kicking the solver, because
// the mod menu cannot: the menu is shut during a showcase or a render, and a
// number that only exists while an ImGui tab is open is no use for either.
//
// The value shown is the RUNNING one. L* is monotonic -- every further input
// demands at least as much precision as the run so far -- so m_perInput holds
// the value after each input and the display walks it as the player passes
// them, climbing click by click. The percentage is how far through the total
// that running value has got, which is what makes it read as progress through
// the level's difficulty rather than through its length.
void FrameWindowAnalyzer::updateLStarHud(PlayLayer* pl) {
    auto const& fw = SLSettings::get()->frameWindow;
    auto* solver = lstar::Solver::get();

    auto const drop = [&] {
        for (char const* id :
             {"framewindow-lstar-pct", "framewindow-lstar-val"})
            if (auto* n = pl->m_uiLayer->getChildByID(id)) n->removeFromParent();
    };

    if (!fw.lstarEnabled || !fw.lstarHud || m_results.empty()) {
        drop();
        return;
    }

    if (solver->dirty() && !solver->running() && !m_running) {
        auto inputs = this->precisionInputs();
        std::sort(inputs.begin(), inputs.end(),
                  [](lstar::Input const& a, lstar::Input const& b) {
                      return a.m_frame < b.m_frame;
                  });
        m_lstarFrames.clear();
        m_lstarFrames.reserve(inputs.size());
        for (auto const& in : inputs) m_lstarFrames.push_back(in.m_frame);

        lstar::Settings ls;
        ls.m_tps = this->resultsTps();  // measured TPS, not current -- from anticroom's version
        ls.m_respawnSeconds = fw.lstarRespawn;
        ls.m_targetSeconds = fw.lstarTarget > 0.0 ? fw.lstarTarget : 86400.0;
        ls.m_useNerve = fw.lstarUseNerve;
        ls.m_nerve = fw.lstarNerve;
        ls.m_useFatigue = fw.lstarUseFatigue;
        ls.m_fatigue = fw.lstarFatigue;
        ls.m_useCps = fw.lstarUseCps;
        ls.m_cps = fw.lstarCps;
        solver->start(std::move(inputs), ls);
    }

    auto const& res = solver->result();
    if (!res.m_ok || res.m_perInput.empty()) {
        drop();
        return;
    }

    // How many of the measured inputs the player has already passed.
    uint32_t const frame = Bot::get()->updater().getFrame();
    size_t passed = static_cast<size_t>(
        std::upper_bound(m_lstarFrames.begin(), m_lstarFrames.end(), frame) -
        m_lstarFrames.begin());
    passed = std::min(passed, res.m_perInput.size());

    double const total = res.m_perInput.back();
    double const now = passed == 0 ? 0.0 : res.m_perInput[passed - 1];
    double const pct = total > 0.0 ? now / total * 100.0 : 0.0;

    float const scale = std::max(0.1f, fw.lstarHudScale);

    auto const put = [&](char const* id, std::string const& text, float y) {
        auto* label =
            static_cast<CCLabelBMFont*>(pl->m_uiLayer->getChildByID(id));
        if (!label) {
            label = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
            label->setID(id);
            label->setAnchorPoint({0.f, 0.f});
            pl->m_uiLayer->addChild(label);
        } else {
            label->setString(text.c_str());
        }
        label->setScale(scale);
        label->setPosition({8.f, y});
        return label->getContentSize().height * scale;
    };

    // GucciBot (2026-12-27): on top of visual difficulty's panel when that's
    // there; it runs along the bottom.
    float const low = 8.f + gucci::visual::Overlay::get().panelShare() *
                                CCDirector::get()->getWinSize().height;
    float const valH = put("framewindow-lstar-val",
                           fmt::format("{:.2f}", now), low);
    put("framewindow-lstar-pct", fmt::format("{:.2f}%", pct),
        low + valH * 0.86f);
}

static CCTexture2D* hudGlowTexture() {
    static CCTexture2D* cached = nullptr;
    if (cached) return cached;

    constexpr int SIZE = 192;
    std::vector<uint8_t> pixels(static_cast<size_t>(SIZE) * SIZE * 4);

    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            float const dx = (static_cast<float>(x) + 0.5f) / SIZE * 2.f - 1.f;
            float const dy = (static_cast<float>(y) + 0.5f) / SIZE * 2.f - 1.f;

            float const dist = std::sqrt(dx * dx + dy * dy);
            float const alpha = std::pow(std::clamp(1.f - dist, 0.f, 1.f), 2.6f);

            size_t const i = (static_cast<size_t>(y) * SIZE + x) * 4;
            pixels[i + 0] = 255;
            pixels[i + 1] = 255;
            pixels[i + 2] = 255;
            pixels[i + 3] =
                static_cast<uint8_t>(std::lround(alpha * 255.f));
        }
    }

    auto* tex = new CCTexture2D();
    if (!tex->initWithData(pixels.data(), kCCTexture2DPixelFormat_RGBA8888,
                           SIZE, SIZE, CCSize(SIZE, SIZE))) {
        tex->release();
        return nullptr;
    }

    tex->setAntiAliasTexParameters();
    cached = tex;
    return cached;
}

void FrameWindowAnalyzer::rebuildHud(PlayLayer* pl) {
    if (auto* old = pl->m_uiLayer->getChildByID("framewindow-hud"_spr))
        old->removeFromParent();

    auto* hud = CCNode::create();
    hud->setID("framewindow-hud"_spr);
    hud->setAnchorPoint({0.f, 1.f});
    hud->setPosition({8.f, CCDirector::get()->getWinSize().height - 8.f});
    pl->m_uiLayer->addChild(hud, 9999);

    auto const& tiers = this->hudBands();

    auto const lift = [](float v) {
        return static_cast<GLubyte>(
            std::clamp(v + (1.f - v) * 0.10f, 0.f, 1.f) * 255.f);
    };

    if (auto* tex = hudGlowTexture()) {
        auto* flash = CCSprite::createWithTexture(tex);
        flash->setID("framewindow-flash");
        flash->setVisible(false);
        flash->setBlendFunc({GL_SRC_ALPHA, GL_ONE});
        hud->addChild(flash, -1);
    }

        float const scale = std::max(0.1f, SLSettings::get()->frameWindow.hudScale);
    float constexpr gutter = 6.f;

    struct Row {
        FrameWindowTier const* m_tier;
        CCLabelBMFont* m_name;
    };
    std::vector<Row> rows;
    float widest = 0.f;

    for (auto const& tier : tiers) {
        if (!tier.showInHud) continue;
        // GucciBot (2026-11-16): a group's later bands are on its first one's row.
        if (this->legendRowOf(tier.id) != tier.id) continue;

        std::string const group = legendGroupName(tier.group);
        std::string const name =
            !group.empty() ? group
            : tier.text.empty()
                ? (tier.minWindow == tier.maxWindow
                       ? fmt::format("{:g}", tier.minWindow)
                       : fmt::format("{:g}-{:g}", tier.minWindow, tier.maxWindow))
                : tier.text;

        auto* label = CCLabelBMFont::create(
            fmt::format("{}:", name).c_str(), "bigFont.fnt");
        label->setAnchorPoint({0.f, 1.f});
        label->setScale(scale);
        label->setColor({lift(tier.color[0]), lift(tier.color[1]),
                         lift(tier.color[2])});
        label->setOpacity(
            static_cast<GLubyte>(std::clamp(tier.color[3], 0.f, 1.f) * 255.f));

        widest = std::max(widest, label->getScaledContentSize().width);
        rows.push_back({&tier, label});
    }

    float y = 0.f;
    for (auto const& row : rows) {
        auto const& tier = *row.m_tier;

        row.m_name->setPosition({0.f, y});
        hud->addChild(row.m_name);

        auto* count = CCLabelBMFont::create("0", "bigFont.fnt");
        count->setAnchorPoint({0.f, 1.f});
        count->setPosition({widest + gutter, y});
        count->setScale(scale);
        count->setColor({lift(tier.color[0]), lift(tier.color[1]),
                         lift(tier.color[2])});
        count->setOpacity(
            static_cast<GLubyte>(std::clamp(tier.color[3], 0.f, 1.f) * 255.f));
        count->setID(fmt::format("framewindow-count-{}", tier.id));
        hud->addChild(count);

        y -= row.m_name->getContentSize().height * scale * 0.80f;
    }

    m_hudBuiltGeneration = m_generation;
    m_hudBuiltTiers = tiers.size();
}

void FrameWindowAnalyzer::refreshHudCounts(PlayLayer* pl) {
    auto* hud = pl->m_uiLayer->getChildByID("framewindow-hud"_spr);
    if (!hud) return;

    // GucciBot (2026-11-16): a row's count is its bands' together (legend
    // groups); a band without a group is a row of its own.
    std::map<int, int> rows;
    for (auto const& [id, n] : m_hudCounts)
        rows[this->legendRowOf(id)] += n;
    for (auto const& tier : this->hudBands()) {
        auto* node = hud->getChildByID(fmt::format("framewindow-count-{}", tier.id));
        if (auto* label = typeinfo_cast<CCLabelBMFont*>(node)) {
            auto const it = rows.find(tier.id);
            label->setString(
                fmt::format("{}", it == rows.end() ? 0 : it->second)
                    .c_str());
        }
    }
}

void FrameWindowAnalyzer::updateHudFlash(PlayLayer* pl, uint32_t frame,
                                        double tps) {
    constexpr float GLOW_SPAN = 3.2f;

    auto* hud = pl->m_uiLayer->getChildByID("framewindow-hud"_spr);
    if (!hud) return;

    auto* glow =
        typeinfo_cast<CCSprite*>(hud->getChildByID("framewindow-flash"));

    float amount = 0.f;
    if (m_hudFlashActive && frame >= m_hudFlashFrame) {
        double const span =
            std::max(1.0, HUD_FLASH_SECONDS * (tps > 0.0 ? tps : 240.0));
        double const age = static_cast<double>(frame - m_hudFlashFrame);

        amount = static_cast<float>(std::clamp(1.0 - age / span, 0.0, 1.0));
        if (amount <= 0.f) m_hudFlashActive = false;
    } else {
        m_hudFlashActive = false;
    }

    auto const lift = [](float v) {
        return std::clamp(v + (1.f - v) * 0.10f, 0.f, 1.f);
    };

    CCLabelBMFont* lit = nullptr;

    for (auto const& tier : this->hudBands()) {
        auto* node =
            hud->getChildByID(fmt::format("framewindow-count-{}", tier.id));
        auto* label = typeinfo_cast<CCLabelBMFont*>(node);
        if (!label) continue;

        // A band in a group lights its group's row.
        bool const flashing = m_hudFlashActive && m_hudFlashTier >= 0 &&
                              tier.id == this->legendRowOf(m_hudFlashTier);
        float const mix = flashing ? amount : 0.f;

        auto const chan = [&](int i) {
            float const base = lift(tier.color[i]);
            return static_cast<GLubyte>(
                std::clamp(base + (1.f - base) * mix, 0.f, 1.f) * 255.f);
        };

        label->setColor({chan(0), chan(1), chan(2)});

        if (flashing) lit = label;
    }

    if (!glow) return;

    if (!lit || amount <= 0.f) {
        glow->setVisible(false);
        return;
    }

    CCSize const size = lit->getScaledContentSize();
    CCPoint const at = lit->getPosition();

    glow->setVisible(true);
    glow->setPosition({at.x + size.width * 0.5f, at.y - size.height * 0.5f});
    glow->setScale(size.height * GLOW_SPAN /
                   static_cast<float>(glow->getTexture()->getPixelsHigh()));
    glow->setOpacity(static_cast<GLubyte>(std::lround(255.f * amount)));
}

void FrameWindowAnalyzer::recountUpTo(uint32_t frame) {
    m_hudCounts.clear();
    m_hudFlashActive = false;
    m_hudFlashTier = -1;
    m_timingMark = -1;
    for (size_t i = 0; i < m_results.size(); i++) {
        auto const& mk = m_results[i];
        if (mk.frame > frame) continue;
        // GucciBot (2026-10-29): the marks the live loop (updateDisplay)
        // passes over, it skips here too: the legend counted unbounded and
        // hidden ones after a respawn, a backward seek or a look change.
        if (mk.desynced || mk.unbounded || mk.hidden) continue;
        if (auto const* tier = this->displayTierFor(mk)) {
            m_hudCounts[tier->id]++;
            m_timingMark = static_cast<int>(i);
        }
    }
}

// GucciBot (2026-11-15): Share my windows' counts (ui/share), the legend's
// own: the marks recountUpTo skips are skipped here too.
FrameWindowTier const* FrameWindowAnalyzer::legendTierFor(
    FrameWindowMark const& mk) const {
    if (mk.desynced || mk.unbounded || mk.hidden) return nullptr;
    return this->displayTierFor(mk);
}

// GucciBot (2026-11-16): a legend group's name without the spaces around it,
// so "Good " and "Good" are one group (the menu keeps them while typing).
static std::string legendGroupName(std::string const& g) {
    auto const a = g.find_first_not_of(" 	");
    if (a == std::string::npos) return {};
    auto const b = g.find_last_not_of(" 	");
    return g.substr(a, b - a + 1);
}

int FrameWindowAnalyzer::legendRowOf(int tierId) const {
    auto const& bands = this->hudBands();
    auto const it = std::find_if(bands.begin(), bands.end(),
                                 [&](FrameWindowTier const& t) { return t.id == tierId; });
    if (it == bands.end() || !it->showInHud) return tierId;
    auto const group = legendGroupName(it->group);
    if (group.empty()) return tierId;
    for (auto const& t : bands)
        if (t.showInHud && legendGroupName(t.group) == group) return t.id;
    return tierId;
}

std::vector<std::pair<FrameWindowTier, int>> FrameWindowAnalyzer::legendTotals()
    const {
    std::vector<std::pair<FrameWindowTier, int>> out;
    // One entry per legend row: a group's is its first band, labelled with
    // the group's name (GucciBot, 2026-11-16).
    for (auto const& tier : this->hudBands()) {
        if (!tier.showInHud || this->legendRowOf(tier.id) != tier.id) continue;
        out.push_back({tier, 0});
        if (auto const g = legendGroupName(tier.group); !g.empty()) out.back().first.text = g;
    }
    for (auto const& mk : m_results) {
        auto const* tier = this->legendTierFor(mk);
        if (!tier) continue;
        int const row = this->legendRowOf(tier->id);
        for (auto& r : out)
            if (r.first.id == row) {
                r.second++;
                break;
            }
    }
    return out;
}

// GucciBot (2026-10-29): the display was rebuilt mid-level (a look change, an
// edit to the windows, playback switched on), which wiped the markers the
// player had passed, and nothing drew them again. The ones from the last few
// seconds go back, the way the player left them: no sound and no HUD flash
// (recountUpTo has counted them), with the text messages. Older ones are off
// the screen, and cullOffscreen drops any that are. At the level's start
// there is nothing to put back.
void FrameWindowAnalyzer::redrawPassed(PlayLayer* pl, uint32_t frame) {
    double const tps = Bot::get()->updater().m_tps;
    uint32_t const back = static_cast<uint32_t>(4.0 * (tps > 0.0 ? tps : 240.0));
    uint32_t const from = frame > back ? frame - back : 0;
    for (auto const& mk : m_results) {
        if (mk.frame < from || mk.frame > frame) continue;
        // The live loop's rules (updateDisplay).
        if (mk.unbounded || mk.hidden) continue;
        if (mk.desynced && !m_showDesynced->inner()) continue;
        auto const* tier = mk.desynced ? nullptr : this->displayTierFor(mk);
        if (!mk.desynced && !tier) continue;
        int& lastSpawn = movesPlayer2(pl, mk.player2) ? m_lastSpawn2P : m_lastSpawn1P;
        if (static_cast<int>(mk.frame) == lastSpawn) continue;
        lastSpawn = static_cast<int>(mk.frame);
        this->spawnMarker(pl, mk, tier, true);
    }
    this->spawnMessages(pl, frame);
    this->cullOffscreen(pl);
}

int FrameWindowAnalyzer::displayWindow(FrameWindowMark const& mk) const {
    if (mk.dependent > 0.f)
        return std::max(1, static_cast<int>(std::floor(mk.dependent)));
    if (mk.subframe > 0.f && !(mk.cbf && m_cbfWholeMarkers->inner()))
        return std::max(1, static_cast<int>(std::floor(mk.subframe)));
    return mk.window;
}

void FrameWindowAnalyzer::updateDisplay(PlayLayer* pl) {
    auto& updater = Bot::get()->updater();
    uint32_t const frame = updater.getFrame();

    bool const markers = m_showMarkers->inner();
    bool const hud = m_showHud->inner();

    if (!m_haveLastFrame) {
        if (auto* c = pl->m_uiLayer->getChildByID("framewindow-markers"_spr))
            c->removeAllChildren();
        this->dropMarkers();
        m_lastSpawn1P = -1;
        m_lastSpawn2P = -1;
        m_messageSpawned.assign(m_messages.size(), 0);
        FrameWindowSound::stopAll();

        m_haveLastFrame = true;
        m_lastFrame = frame;
        this->recountUpTo(frame);
        if (markers) this->redrawPassed(pl, frame);
        if (hud) {
            this->rebuildHud(pl);
            this->refreshHudCounts(pl);
        }
        this->refreshTiming(pl);
        return;
    }

    if (frame < m_lastFrame) {
        if (auto* c = pl->m_uiLayer->getChildByID("framewindow-markers"_spr))
            c->removeAllChildren();
        this->dropMarkers();
        m_lastSpawn1P = -1;
        m_lastSpawn2P = -1;
        m_messageSpawned.assign(m_messages.size(), 0);
        FrameWindowSound::stopAll();
        this->recountUpTo(frame);
        m_lastFrame = frame;
        if (hud) this->refreshHudCounts(pl);
        this->refreshTiming(pl);
        return;
    }

    if (frame > m_lastFrame) {
        double const tps = updater.m_tps;
        bool const seeking =
            static_cast<double>(frame - m_lastFrame) > std::max(1.0, tps);

        bool changed = false;
        for (size_t mi = 0; mi < m_results.size(); mi++) {
            auto const& mk = m_results[mi];
            if (mk.frame <= m_lastFrame) continue;
            if (mk.frame > frame) continue;

            if (mk.unbounded || mk.hidden) continue;

            if (mk.desynced && !m_showDesynced->inner()) continue;

            auto const* tier =
                mk.desynced ? nullptr : this->displayTierFor(mk);
            if (!mk.desynced && !tier) continue;

            // GucciBot (2026-10-23, #27): one marker a frame per player the
            // markers stand on, not per flag: in a 1-player level a pair of
            // inputs flagged player 1 and player 2 on one tick is one click,
            // and both would draw the same marker and twin.
            int& lastSpawn = movesPlayer2(pl, mk.player2) ? m_lastSpawn2P
                                                           : m_lastSpawn1P;
            if (markers && static_cast<int>(mk.frame) != lastSpawn) {
                lastSpawn = static_cast<int>(mk.frame);
                this->spawnMarker(pl, mk, tier);
            }

            if (tier) {
                m_hudCounts[tier->id]++;
                m_timingMark = static_cast<int>(mi);
                changed = true;

                if (!seeking) {
                    m_hudFlashTier = tier->id;
                    m_hudFlashFrame = mk.frame;
                    m_hudFlashActive = true;
                } else {
                    m_hudFlashActive = false;
                }

                if (!seeking && m_playSounds->inner() && !mk.desynced) {
                    std::string const clip =
                        tier->audioPath.empty()
                            ? fmt::format("{}f SFX.mp3",
                                          std::clamp<int>(
                                              this->displayWindow(mk), 0, 6))
                            : tier->audioPath;
                    FrameWindowSound::play(clip, m_soundVolume->inner());
                }
            }
        }

        if (markers) this->spawnMessages(pl, frame);

        m_lastFrame = frame;
        if (hud && changed) this->refreshHudCounts(pl);
        if (changed) this->refreshTiming(pl);
        if (markers) this->cullOffscreen(pl);
    }
}

static char const* stageName(int stage) {
    switch (stage) {
        case 0: return "idle";
        case 1: return "capture";
        case 2: return "setup";
        case 3: return "advance";
        case 4: return "snapshot";
        case 5: return "probe";
        case 6: return "recover";
        case 7: return "rewind";
        case 8: return "dependent";
        case 9: return "suggest";
        case 10: return "middle";
        default: return "finish";
    }
}

void FrameWindowAnalyzer::updateProgressOverlay(PlayLayer* pl) {
    auto* node = pl->m_uiLayer->getChildByID("framewindow-progress"_spr);

    if (!m_running || !m_verbose->inner() || !m_analysisOverlay->inner()) {
        if (node) node->removeFromParent();
        return;
    }

    auto& updater = Bot::get()->updater();

    double const elapsed =
        std::chrono::duration<double>(Clock::now() - m_runStart).count();
    double const frac = m_total ? static_cast<double>(m_index) /
                                      static_cast<double>(m_total)
                                : 0.0;
    // GucciBot (2026-11-15): from where the probing started, so a Continue
    // that starts at 85% doesn't read as nearly done after a minute.
    double const base = m_total && m_index >= m_probeStartIndex
                            ? static_cast<double>(m_probeStartIndex) / static_cast<double>(m_total)
                            : 0.0;
    double const eta = frac - base > 0.001 ? elapsed * (1.0 - frac) / (frac - base) : 0.0;

    double const usPerTick =
        m_stepCount > 0
            ? static_cast<double>(m_stepNanos) / 1000.0 /
                  static_cast<double>(m_stepCount)
            : 0.0;
    double const legsPerSec =
        elapsed > 0.1 ? static_cast<double>(m_legCounter) / elapsed : 0.0;

    int tickShift = m_shift;
    double fraction = 0.0;
    this->splitSlots(m_shift, tickShift, fraction);

    char const* phase = m_phase == Phase::Nominal   ? "nominal"
                        : m_phase == Phase::Earlier ? "earlier"
                        : m_phase == Phase::Later   ? "later"
                                                    : "subframe";

    std::string flags;
    auto flag = [&](bool on, char const* name) {
        if (on) flags += (flags.empty() ? "" : " "), flags += name;
    };
    flag(m_noclip, "noclip");
    flag(m_pathDiverged, "diverged");
    flag(m_clamped, "clamped");
    flag(m_nominalDied, "nomdied");
    flag(m_bisect, "bisect");
    flag(m_scanning, "scan");
    flag(m_gallopping, "gallop");
    flag(m_seedLeg, "seed");  // GucciBot (2026-10-23): a Faster sub-tick search check
    flag(m_captureNoclip, "capdied");
    flag(m_restoreFailed, "RESTOREFAIL");
    flag(m_shiftMode == ShiftMode::Buffer, "buffer");
    flag(m_shiftMode == ShiftMode::Steer, "steer");  // GucciBot (2026-11-10): Ship Steering
    if (flags.empty()) flags = "-";

    std::string const sample =
        m_index < m_samples.size()
            ? fmt::format("f{} p{} {} gm={}", m_samples[m_index].frame,
                          m_samples[m_index].player2 ? 2 : 1,
                          m_samples[m_index].release ? "rel" : "press",
                          m_samples[m_index].gamemode)
            : std::string("-");

    std::string extra;
    if (m_entryActive)
        extra += fmt::format("\nentry  prev{:+d}  {} left  span {}..{}",
                             m_entryOffset, m_entryQueue.size(), m_entryMin,
                             m_entryMax);
    if (m_stageId == Stage::ResolveSetup && !m_setupGroups.empty()) {
        std::string combo;
        for (int o : m_setupCombo) combo += fmt::format("{:+d} ", o);
        extra += fmt::format(
            "\nsetup  group {}/{}  leader {:+d}  combo [{}] survivors {}",
            m_setupGroupCursor + 1, m_setupGroups.size(), m_setupLeaderShift,
            combo, m_setupSurvivors.size());
    }

    std::string const text = fmt::format(
        "{}  click {}/{}  {:.0f}%  {:.0f}s  eta {:.0f}s\n"
        "at {}\n"
        "frame {}  branch {}  rec {}  target {}\n"
        "{}  shift {:+d} -> tick{:+d} @{:.3f}  range -{}..+{}\n"
        "win {}  low {}  high {}  valid {}  slots {}x\n"
        "leg {}  {:.1f}/s  ticks {}  {:.1f}us/tick\n"
        "done {} skipped {} desync {}\n"
        "{}{}",
        stageName(static_cast<int>(m_stageId)), m_index + 1, m_total,
        frac * 100.0, elapsed, eta, sample, updater.getFrame(), m_branchFrame,
        m_recorded, m_testTarget, phase, m_shift, tickShift, fraction, m_maxNeg,
        m_maxPos, m_fine > 1 ? m_coarseWindow : m_validCount, m_low, m_high,
        m_validCount, std::max<int64_t>(1, m_fine), m_legCounter, legsPerSec,
        m_stepCount, usPerTick, m_measured, m_skipped, m_desynced, flags,
        extra);

    auto* label = typeinfo_cast<cocos2d::CCLabelBMFont*>(node);
    if (!label) {
        label = cocos2d::CCLabelBMFont::create(text.c_str(), "chatFont.fnt");
        if (!label) return;
        label->setID("framewindow-progress"_spr);
        label->setAnchorPoint({0.f, 0.f});
        label->setScale(0.45f);
        label->setOpacity(220);
        pl->m_uiLayer->addChild(label, 1000);
    } else {
        label->setString(text.c_str());
    }

    label->setPosition({6.f, 6.f});
    label->setColor(m_restoreFailed ? cocos2d::ccColor3B{255, 110, 110}
                                    : cocos2d::ccColor3B{190, 230, 255});
}

// ---- GucciBot (2026-10-23): the Leg Trail -----------------------------------
//
// anticroom's antics-counter has one since beta.5 ("shows what the auto frame
// window counter is doing during a run", improved in beta.6). We have the
// changelog, not the code, so the look is ours. Each test run (a leg) is taken
// tick by tick from the engine's settled point (noteLegTick), and drawn in the
// level's object layer, as the macro path is: it sits on the level, zooms
// with it, and turns with a mirror portal's flip, which a marker in the UI
// layer has to be moved by hand for (cullOffscreen). Under it, a thin white
// line of the capture's own run. The leg playing is yellow; one that reached
// its target is green, one that died red, with an X where it died; older legs
// fade. The legs are the input under test's: the first leg of the next input
// clears them, and only the newest LEG_TRAIL_KEEP stay.
//
// It costs nothing while Calculate isn't running: noteLegTick checks one flag
// and updateLegTrail a few, and the nodes go when the run finishes.

// A point closer than this to the last one adds nothing.
static constexpr float LEG_STEP = 2.5f;
// One that carries on in a straight line (flat ground, a ship held level)
// stretches the last segment instead of adding one, up to this long...
static constexpr float LEG_RUN = 40.f;
// ...while the turn stays under this (the sine of about 1.7 degrees).
static constexpr float LEG_BEND = 0.03f;
// The x of a point that breaks a line.
static constexpr float LEG_BREAK = -1e9f;
static constexpr size_t LEG_LINE_MAX = 4096;
// The capture's line is drawn this many ticks either side of the input's
// legs, not the whole level.
static constexpr int LEG_CAPTURE_MARGIN = 480;

static bool isLegBreak(cocos2d::CCPoint const& p) { return p.x < -1e8f; }

static void breakLegLine(std::vector<cocos2d::CCPoint>& line) {
    if (!line.empty() && !isLegBreak(line.back()))
        line.push_back({LEG_BREAK, LEG_BREAK});
}

// Adds p to a line, thinned. Returns whether the line changed.
static bool addLegPoint(std::vector<cocos2d::CCPoint>& line, cocos2d::CCPoint p) {
    if (line.empty() || isLegBreak(line.back())) {
        line.push_back(p);
        return true;
    }
    auto& last = line.back();
    float const dx = p.x - last.x;
    float const dy = p.y - last.y;
    float const step = dx * dx + dy * dy;
    if (step < LEG_STEP * LEG_STEP) return false;
    if (line.size() >= 2 && !isLegBreak(line[line.size() - 2])) {
        auto const& a = line[line.size() - 2];
        float const ux = last.x - a.x;
        float const uy = last.y - a.y;
        float const rx = p.x - a.x;
        float const ry = p.y - a.y;
        float const cross = ux * dy - uy * dx;
        if (ux * dx + uy * dy > 0.f && rx * rx + ry * ry <= LEG_RUN * LEG_RUN &&
            cross * cross <= LEG_BEND * LEG_BEND * (ux * ux + uy * uy) * step) {
            last = p;
            return true;
        }
    }
    if (line.size() >= LEG_LINE_MAX) return false;
    line.push_back(p);
    return true;
}

// A point a line has to end on (where it died, or reached its target),
// unless the last tick put it there already.
static void endLegLine(std::vector<cocos2d::CCPoint>& line, cocos2d::CCPoint p) {
    if (line.empty() || line.back().x != p.x || line.back().y != p.y)
        line.push_back(p);
}

static void drawLegLine(cocos2d::CCDrawNode* node,
                        std::vector<cocos2d::CCPoint> const& line, float radius,
                        cocos2d::ccColor4F const& color) {
    for (size_t k = 1; k < line.size(); k++) {
        auto const& a = line[k - 1];
        auto const& b = line[k];
        // (A segment of no length has no direction to draw it by.)
        if (isLegBreak(a) || isLegBreak(b) || (a.x == b.x && a.y == b.y)) continue;
        node->drawSegment(a, b, radius, color);
    }
}

// GucciBot (2026-11-18): held, not found by ID each frame. In a level with a
// shader GD moves children out of the object layer they were added to (on
// KOCMOC a trail node was in another layer one frame later), so the old ID
// search missed the pair it made the frame before and made a new one every
// frame: about 2 draw nodes a drawn frame for the whole run, and the run's end
// removed only the newest pair, so the rest stayed drawn in the level through
// restarts and playback (2026-11-18 test pass, S6: 1,064 nodes after one range
// run). `held` keeps its own reference; a node that's no longer under this
// level (it closed, or another opened) is let go and a new one made.
static bool underLayer(cocos2d::CCNode* node, cocos2d::CCNode* root) {
    for (auto* n = node; n; n = n->getParent())
        if (n == root) return true;
    return false;
}

static void letGoLegNode(cocos2d::CCDrawNode*& held) {
    if (!held) return;
    held->removeFromParent();
    held->release();
    held = nullptr;
}

static cocos2d::CCDrawNode* legTrailNode(PlayLayer* pl, cocos2d::CCDrawNode*& held,
                                         char const* id, int z, bool& created) {
    created = false;
    if (held && underLayer(held, pl)) return held;
    letGoLegNode(held);
    auto* node = cocos2d::CCDrawNode::create();
    if (!node) return nullptr;
    node->setID(id);
    node->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
    node->m_bUseArea = false;  // as the macro path has it (macropath.cpp)
    pl->m_objectLayer->addChild(node, z);
    node->retain();
    held = node;
    created = true;
    return node;
}

// Any node of ours left in the layers GD puts level things in (one made by
// a build before the fix above, say), by ID: only their own children, which
// are few next to the objects (those sit in batch nodes).
static void sweepLegNodes(PlayLayer* pl) {
    for (cocos2d::CCNode* layer : {static_cast<cocos2d::CCNode*>(pl->m_objectLayer),
                                   static_cast<cocos2d::CCNode*>(pl->m_inShaderObjectLayer),
                                   static_cast<cocos2d::CCNode*>(pl->m_aboveShaderObjectLayer)}) {
        if (!layer) continue;
        for (char const* id : {"framewindow-leg-trail"_spr, "framewindow-leg-capture"_spr})
            while (auto* node = layer->getChildByID(id)) node->removeFromParent();
    }
}

void FrameWindowAnalyzer::openTrailLeg() {
    if (!m_running || !SLSettings::get()->frameWindow.legTrail) return;
    auto* pl = PlayLayer::get();
    if (!pl || m_index >= m_samples.size()) return;

    if (m_index != m_trailSample) {
        m_trailLegs.clear();
        m_trailSample = m_index;
    }
    // One that was never judged (nothing leaves one) isn't drawn as either.
    if (m_legOpen && !m_trailLegs.empty()) m_trailLegs.pop_back();

    // Room for this one: the newest LEG_TRAIL_KEEP, and within the point
    // budget, so long legs (a big Horizon) keep fewer.
    size_t points = 0;
    for (auto const& leg : m_trailLegs)
        points += leg.line[0].size() + leg.line[1].size();
    size_t drop = 0;
    while (drop < m_trailLegs.size() &&
           (m_trailLegs.size() - drop >= LEG_TRAIL_KEEP ||
            points > LEG_TRAIL_POINTS)) {
        points -= m_trailLegs[drop].line[0].size() +
                  m_trailLegs[drop].line[1].size();
        drop++;
    }
    m_trailLegs.erase(m_trailLegs.begin(),
                      m_trailLegs.begin() + static_cast<std::ptrdiff_t>(drop));

    // Which player to follow is movesPlayer2's rule: in a 2-player level the
    // player the stored flag moves when played (the flag itself outside
    // platformer, Flip 2-Player Controls on or off). In a 1-player level the
    // click moves both, so player 2 is drawn too while it's in a dual.
    bool const twoPlayer =
        pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode;
    TrailLeg leg;
    leg.player2 = movesPlayer2(pl, m_samples[m_index].player2);
    leg.twin = !twoPlayer;
    m_trailLegs.push_back(std::move(leg));
    m_legOpen = true;
    m_trailVersion++;
    // Where it starts: the branch the restore just put the player at.
    this->recordLegTick(pl);
}

void FrameWindowAnalyzer::recordLegTick(GJBaseGameLayer* pl) {
    if (!pl || m_trailLegs.empty()) return;
    auto& leg = m_trailLegs.back();
    // After the death the rest of a batch still steps (the death is
    // swallowed); none of that is the leg's.
    if (leg.died) return;

    bool const dual = pl->m_gameState.m_isDualMode && pl->m_player2;
    bool const onP2 = leg.player2 && dual;
    auto* p = onP2 ? pl->m_player2 : pl->m_player1;
    if (!p) return;

    bool changed = false;
    if (onP2 != leg.onP2) {
        breakLegLine(leg.line[0]);
        leg.onP2 = onP2;
    }
    changed |= addLegPoint(leg.line[0], p->m_position);
    if (leg.twin) {
        if (dual)
            changed |= addLegPoint(leg.line[1], pl->m_player2->m_position);
        else
            breakLegLine(leg.line[1]);
    }
    if (changed) m_trailVersion++;
}

void FrameWindowAnalyzer::noteTrailDeath(PlayerObject* p) {
    if (!m_legOpen || m_trailLegs.empty() || !p) return;
    auto& leg = m_trailLegs.back();
    if (leg.died) return;
    leg.died = true;
    leg.deathAt = p->m_position;

    // The dying player's own line ends on the X. (In a 2-player level the
    // other player's line isn't drawn; the X still marks where it died.)
    auto* pl = PlayLayer::get();
    bool const isP2 = pl && p == pl->m_player2;
    if (isP2 == leg.onP2)
        endLegLine(leg.line[0], p->m_position);
    else if (leg.twin && isP2)
        endLegLine(leg.line[1], p->m_position);
    m_trailVersion++;
}

void FrameWindowAnalyzer::closeTrailLeg(bool survived) {
    if (!m_legOpen || m_trailLegs.empty()) {
        m_legOpen = false;
        return;
    }
    m_legOpen = false;
    auto& leg = m_trailLegs.back();
    leg.end = survived ? LegEnd::Passed : LegEnd::Died;
    // Where it ended: its target, or for a death that didn't come through
    // destroyPlayer, where the player stood when stepToward saw it.
    if (!leg.died) {
        if (auto* pl = PlayLayer::get()) {
            auto* p = leg.onP2 && pl->m_player2 ? pl->m_player2 : pl->m_player1;
            if (p) {
                endLegLine(leg.line[0], p->m_position);
                if (!survived) {
                    leg.died = true;
                    leg.deathAt = p->m_position;
                }
            }
        }
    }
    m_trailVersion++;
}

void FrameWindowAnalyzer::dropLegTrail() {
    m_trailLegs.clear();
    m_trailSample = NO_INDEX;
    m_legOpen = false;
    m_trailVersion++;
    m_trailDrawn = UINT32_MAX;
    m_trailCaptureFrom = 0;
    m_trailCaptureTo = 0;
    // (Wherever GD has moved them: see legTrailNode.)
    letGoLegNode(m_legTrailNode);
    letGoLegNode(m_legCaptureNode);
    if (!m_trailShown) return;
    m_trailShown = false;
    if (auto* pl = PlayLayer::get()) sweepLegNodes(pl);
}

void FrameWindowAnalyzer::updateLegTrail(PlayLayer* pl) {
    if (!m_running || !SLSettings::get()->frameWindow.legTrail || !pl ||
        !pl->m_objectLayer) {
        // Nothing running, or switched off mid-run: nothing stays behind.
        if (m_trailShown || m_legOpen || !m_trailLegs.empty())
            this->dropLegTrail();
        return;
    }

    bool created = false;
    auto* capture =
        legTrailNode(pl, m_legCaptureNode, "framewindow-leg-capture"_spr, 1602, created);
    if (created) m_trailCaptureFrom = m_trailCaptureTo = 0;
    auto* legs = legTrailNode(pl, m_legTrailNode, "framewindow-leg-trail"_spr, 1603, created);
    if (created) m_trailDrawn = UINT32_MAX;
    if (!capture || !legs) return;
    m_trailShown = true;

    // The capture's own run, around the input under test (while the capture
    // plays, behind where it has got to). Drawn again only when that window
    // moves: once an input, and every frame of the capture.
    uint32_t focus = Bot::get()->updater().getFrame();
    if (m_stageId != Stage::Capture && m_index < m_samples.size())
        focus = m_samples[m_index].frame;
    size_t const span =
        static_cast<size_t>(std::max(0, m_horizon) + LEG_CAPTURE_MARGIN);
    size_t const from = focus > span ? focus - span : 0;
    size_t const to =
        std::min(m_capturePath.size(), static_cast<size_t>(focus) + span + 1);
    if (from != m_trailCaptureFrom || to != m_trailCaptureTo) {
        m_trailCaptureFrom = from;
        m_trailCaptureTo = to;
        std::vector<cocos2d::CCPoint> line;
        for (size_t f = from; f < to; f++) {
            if (isLegBreak(m_capturePath[f]))  // a frame the capture never set
                breakLegLine(line);
            else
                addLegPoint(line, m_capturePath[f]);
        }
        capture->clear();
        drawLegLine(capture, line, 0.5f, ccc4f(1.f, 1.f, 1.f, 0.45f));
    }

    if (m_trailDrawn == m_trailVersion) return;
    m_trailDrawn = m_trailVersion;
    legs->clear();

    // The newest finished leg at 0.9, fading to 0.15 for the oldest kept.
    size_t done = 0;
    for (auto const& leg : m_trailLegs)
        if (leg.end != LegEnd::Running) done++;
    size_t rank = 0;
    for (auto const& leg : m_trailLegs) {
        if (leg.end == LegEnd::Running) {
            for (auto const& line : leg.line)
                drawLegLine(legs, line, 1.f, ccc4f(1.f, 0.85f, 0.2f, 1.f));
            continue;
        }
        float const age = done > 1 ? static_cast<float>(done - 1 - rank) /
                                         static_cast<float>(done - 1)
                                   : 0.f;
        rank++;
        float const alpha = 0.9f - 0.75f * age;
        bool const died = leg.end == LegEnd::Died;
        auto const color = died ? ccc4f(1.f, 0.32f, 0.32f, alpha)
                                : ccc4f(0.3f, 0.95f, 0.4f, alpha);
        for (auto const& line : leg.line)
            drawLegLine(legs, line, 0.75f, color);
        if (died && leg.died) {
            float const arm = 5.f;
            auto const at = leg.deathAt;
            auto const cross = ccc4f(1.f, 0.32f, 0.32f, std::min(1.f, alpha + 0.1f));
            legs->drawSegment(ccp(at.x - arm, at.y - arm), ccp(at.x + arm, at.y + arm),
                              1.1f, cross);
            legs->drawSegment(ccp(at.x - arm, at.y + arm), ccp(at.x + arm, at.y - arm),
                              1.1f, cross);
        }
    }
}

void FrameWindowAnalyzer::render(PlayLayer* pl) {
    if (!pl || !pl->m_objectLayer || !pl->m_uiLayer) {
        m_hudBuiltGeneration = UINT32_MAX;
        m_haveLastFrame = false;
        return;
    }

    auto* markers = pl->m_uiLayer->getChildByID("framewindow-markers"_spr);
    auto* hud = pl->m_uiLayer->getChildByID("framewindow-hud"_spr);

    // GucciBot: only while a macro plays. The windows belong to the macro's
    // clicks, and they stayed on screen after playback was turned off - over
    // the player's own attempts (Nigel, 2026-10-17).
    bool const want = m_enabled->inner() && !m_results.empty() && !m_running &&
                      !m_trip.active && Bot::get()->isPlaying();

    if (!want) {
        if (markers) markers->removeFromParent();
        this->dropMarkers();
        if (hud) hud->removeFromParent();
        for (char const* lsid :
             {"framewindow-lstar-pct", "framewindow-lstar-val"})
            if (auto* ls = pl->m_uiLayer->getChildByID(lsid))
                ls->removeFromParent();
        if (auto* t = pl->m_uiLayer->getChildByID("framewindow-timing"_spr))
            t->removeFromParent();
        if (auto* p = pl->m_uiLayer->getChildByID("framewindow-precision"_spr))
            p->removeFromParent();
        m_hudBuiltGeneration = UINT32_MAX;
        m_haveLastFrame = false;
        return;
    }

    auto const& tiers = this->hudBands();
    if (!hud || m_hudBuiltGeneration != m_generation ||
        m_hudBuiltTiers != tiers.size()) {
        if (m_showHud->inner()) {
            this->rebuildHud(pl);
            this->refreshHudCounts(pl);
        }
    }

    if (!m_showHud->inner()) {
        if (auto* h = pl->m_uiLayer->getChildByID("framewindow-hud"_spr))
            h->removeFromParent();
        m_hudBuiltGeneration = UINT32_MAX;
    }

    if (!m_showMarkers->inner() && markers) {
        markers->removeAllChildren();
        this->dropMarkers();
    }

    this->updateDisplay(pl);

    if (m_showHud->inner()) {
        auto& updater = Bot::get()->updater();
        this->updateHudFlash(pl, updater.getFrame(),
                             updater.m_tps);
    }

    if (m_showPrecision->inner()) {
        this->updatePrecisionReadout(pl, Bot::get()->updater().getFrame());
    } else {
        if (auto* p = pl->m_uiLayer->getChildByID("framewindow-precision"_spr))
            p->removeFromParent();
        // GucciBot: the readout that actually draws is ours; clear it too.
        for (char const* lsid : {"framewindow-lstar-pct", "framewindow-lstar-val"})
            if (auto* ls = pl->m_uiLayer->getChildByID(lsid))
                ls->removeFromParent();
    }
}

// GucciBot: anticroom's precision readout and our L* HUD are the same feature
// -- bottom left, percentage stacked over the running value, the way NaN shows
// it. Ours is the one Nigel has checked in-game and it has a scale setting, so
// anticroom's call site drives ours rather than two readouts drawing over each other.
//
// Taken from anticroom's version: the solver is fed the TPS the results were MEASURED
// at (resultsTps), not whatever TPS happens to be set now.
//
// Not taken: anticroom's percentage is (value/total)^2; ours is linear. NaN's formula
// page does not define the in-level percentage (it comes from NaN's videos), so
// this stays as Nigel has seen it until someone checks it against a video.
void FrameWindowAnalyzer::updatePrecisionReadout(PlayLayer* pl, uint32_t) {
    this->updateLStarHud(pl);
}


FrameWindowAnalyzer::PlayheadInput FrameWindowAnalyzer::playheadInput() const {
    PlayheadInput out;

    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    uint32_t const now = Bot::get()->updater().getFrame();
    bool const releases = m_labelReleases->inner();

    // GucciBot (2026-11-16): a same-tick click (groupTickPresses) is one
    // input, numbered and shown as its first press, as the table has it.
    auto const leads = tickLeadsOf(actions, {}, nullptr);
    int presses = 0;
    for (size_t i = 0; i < actions.size(); i++) {
        auto const& a = actions[i];
        if (!isMeasurableInput(a) || a.m_frame > now) continue;
        if (i < leads.size() && leads[i] != NO_INDEX) continue;
        if (a.m_holding) presses++;
        if (!a.m_holding && !releases) continue;

        out.valid = true;
        out.frame = static_cast<uint32_t>(a.m_frame);
        out.player2 = a.m_player2;
        out.release = !a.m_holding;
        out.number = presses;
    }

    if (!out.valid) return out;

    for (size_t i = 0; i < m_results.size(); i++) {
        auto const& mk = m_results[i];
        if (mk.frame == out.frame && mk.player2 == out.player2 &&
            mk.release == out.release) {
            out.mark = static_cast<int>(i);
            break;
        }
    }
    return out;
}

void FrameWindowAnalyzer::applyLabel(int window, float cbf) {
    this->applyLabelTo(this->playheadInput(), window, cbf);
}

void FrameWindowAnalyzer::applyLabelTo(PlayheadInput const& in, int window,
                                       float cbf) {
    if (m_running) return;
    if (!in.valid) return;

    if (window <= 0 && cbf <= 0.f) {
        if (in.mark < 0) return;
        // GucciBot: a hand entry over Calculate's own count goes back to that
        // count; anything else goes, as before.
        auto& had = m_results[in.mark];
        if (had.manual && had.hadAuto) {
            had.window = had.autoWindow;
            had.subframe = had.autoSubframe;
            had.cbf = had.autoCbf;
            had.manual = false;
            had.hadAuto = false;
        } else {
            auto const anchors = this->anchorMessages();
            m_results.erase(m_results.begin() + in.mark);
            this->reanchorMessages(anchors);
        }
        this->markEdited();
        return;
    }

    auto* pl = PlayLayer::get();
    if (m_results.empty())
        m_resultsTps = Bot::get()->updater().m_tps;

    FrameWindowMark mk;
    if (in.mark >= 0) {
        mk = m_results[in.mark];
        // GucciBot: remember Calculate's own count, for Clear.
        if (!mk.manual) {
            mk.hadAuto = true;
            mk.autoWindow = mk.window;
            mk.autoSubframe = mk.subframe;
            mk.autoCbf = mk.cbf;
        }
    } else {
        mk.frame = in.frame;
        mk.player2 = in.player2;
        mk.release = in.release;

        // GucciBot (2026-10-23, #27): the player the input moves, as the
        // capture takes it (movesPlayer2).
        bool const moved2 = movesPlayer2(pl, in.player2);
        auto* player = pl ? (moved2 ? pl->m_player2 : pl->m_player1) : nullptr;
        // GucciBot (2026-11-10): the player's spot only when the player is at
        // the input (GucciBot keys inputs one frame ahead). Set every window
        // labels inputs far from the player, and every one of them took the
        // player's spot, so their markers piled up there. With no spot the
        // mark stays at (0,0), which spawnMarker reads as "find it when it
        // draws" (the trail or the played path, issue #26).
        uint32_t const now = Bot::get()->updater().getFrame();
        if (player && (in.frame == now || in.frame == now + 1)) {
            mk.position = player->getPosition();
            mk.gamemode = gamemodeOf(player);
        }

        // The trail covers this attempt only, from firstFrame to lastFrame:
        // past those it can't hold the input, and Set every window would
        // scan it once per input. Newest first, as the old loop's last match.
        auto const& trail = Bot::get()->trailBuffer();
        auto const& stream = trail.stream(moved2 ? 1 : 0);
        if (!stream.empty() && in.frame >= trail.firstFrame() && in.frame <= trail.lastFrame()) {
            for (auto t = stream.rbegin(); t != stream.rend(); ++t) {
                if (t->frame != in.frame) continue;
                mk.position = cocos2d::CCPoint((t->rect.minX + t->rect.maxX) * 0.5f,
                                               (t->rect.minY + t->rect.maxY) * 0.5f);
                break;
            }
        }

        if (pl && pl->m_levelLength > 0.f)
            mk.percent = mk.position.x / pl->m_levelLength * 100.f;
    }

    mk.window = window > 0 ? window : std::max(1, (int)std::lround(cbf));
    mk.subframe = cbf > 0.f ? cbf : 0.f;
    mk.cbf = cbf > 0.f;
    mk.desynced = false;
    mk.hidden = false;
    mk.unbounded = false;
    mk.manual = true;

    if (in.mark >= 0) {
        m_results[in.mark] = mk;
    } else {
        auto const anchors = this->anchorMessages();
        auto const at = std::upper_bound(
            m_results.begin(), m_results.end(), mk.frame,
            [](uint32_t f, FrameWindowMark const& m) { return f < m.frame; });
        m_results.insert(at, mk);
        this->reanchorMessages(anchors);
    }
    this->markEdited();
}

// GucciBot (2026-10-23): the windows a list of inputs owns, one each: the
// first one left at its frame, player and kind, as allInputs pairs a row with
// its window. Two inputs can share all three (a platformer Jump and Right on
// one tick), each with a window of its own, and a page of the Every input
// table can hold one of them and not the other: matching every window with
// that key took the other page's one too. In frame order, as m_results is.
static std::vector<size_t> marksOwnedBy(
    std::vector<FrameWindowMark> const& results,
    std::vector<FrameWindowAnalyzer::PlayheadInput> const& inputs) {
    std::vector<size_t> owned;
    for (auto const& in : inputs) {
        if (!in.valid) continue;
        auto const at = std::lower_bound(
            results.begin(), results.end(), in.frame,
            [](FrameWindowMark const& m, uint32_t f) { return m.frame < f; });
        for (auto it = at; it != results.end() && it->frame == in.frame; ++it) {
            auto const k = static_cast<size_t>(it - results.begin());
            if (it->player2 == in.player2 && it->release == in.release &&
                std::find(owned.begin(), owned.end(), k) == owned.end()) {
                owned.push_back(k);
                break;
            }
        }
    }
    return owned;
}

// GucciBot (2026-10-23): a page of the Every input table cleared at once
// (anticroom's antics-counter beta.5 changelog: delete a whole page of frame
// windows in the editor). Each window is found by its frame, player and kind,
// not by index: the table's indices are from before the confirm. A typed
// window goes too, rather than falling back to Calculate's count as a single
// Clear does.
size_t FrameWindowAnalyzer::eraseMarks(std::vector<PlayheadInput> const& inputs) {
    if (m_running || inputs.empty()) return 0;
    auto const owned = marksOwnedBy(m_results, inputs);
    if (owned.empty()) return 0;
    auto const anchors = this->anchorMessages();
    std::vector<char> gone(m_results.size(), 0);
    for (size_t k : owned) gone[k] = 1;
    size_t kept = 0;
    for (size_t k = 0; k < m_results.size(); k++) {
        if (gone[k]) continue;
        if (kept != k) m_results[kept] = std::move(m_results[k]);
        kept++;
    }
    m_results.resize(kept);
    this->reanchorMessages(anchors);
    this->markEdited();
    return owned.size();
}

size_t FrameWindowAnalyzer::countMarks(std::vector<PlayheadInput> const& inputs) const {
    if (m_running || inputs.empty()) return 0;
    return marksOwnedBy(m_results, inputs).size();
}

std::vector<FrameWindowAnalyzer::PlayheadInput> FrameWindowAnalyzer::allInputs(
    bool releases) const {
    std::vector<PlayheadInput> out;
    auto const& actions = Bot::get()->replaySystem().m_actionAtom.m_actions;
    // GucciBot (2026-11-16): the rest of a same-tick click (groupTickPresses)
    // has no window of its own and no row: its row took its first press's
    // window (the same frame, player and kind), and a window typed into it
    // went to the first press. Numbered as one input, as the playhead and
    // Continue number them, so a click's press and release share a number.
    auto const leads = tickLeadsOf(actions, {}, nullptr);
    int presses = 0;
    for (size_t i = 0; i < actions.size(); i++) {
        auto const& a = actions[i];
        if (!isMeasurableInput(a)) continue;
        if (i < leads.size() && leads[i] != NO_INDEX) continue;
        if (a.m_holding) presses++;
        if (!a.m_holding && !releases) continue;
        PlayheadInput in;
        in.valid = true;
        in.frame = static_cast<uint32_t>(a.m_frame);
        in.player2 = a.m_player2;
        in.release = !a.m_holding;
        in.number = presses;
        out.push_back(in);
    }
    // Results are in frame order: one pass pairs them up.
    for (auto& in : out) {
        auto const at = std::lower_bound(
            m_results.begin(), m_results.end(), in.frame,
            [](FrameWindowMark const& m, uint32_t f) { return m.frame < f; });
        for (auto it = at; it != m_results.end() && it->frame == in.frame; ++it)
            if (it->player2 == in.player2 && it->release == in.release) {
                in.mark = static_cast<int>(it - m_results.begin());
                break;
            }
    }
    return out;
}

void FrameWindowAnalyzer::reapplyManual() {
    bool const changed = applyManual(m_results, m_manualKept);
    m_manualKept.clear();
    if (changed) this->markEdited();
}

bool FrameWindowAnalyzer::applyManual(std::vector<FrameWindowMark>& results,
                                      std::vector<FrameWindowMark> const& manual) {
    bool changed = false;
    for (auto const& man : manual) {
        auto it = std::find_if(results.begin(), results.end(), [&](FrameWindowMark const& mk) {
            return mk.frame == man.frame && mk.player2 == man.player2 && mk.release == man.release;
        });
        if (it == results.end()) {
            // Not measured this time: the hand entry stands as it was.
            auto const at = std::upper_bound(
                results.begin(), results.end(), man.frame,
                [](uint32_t f, FrameWindowMark const& m) { return f < m.frame; });
            results.insert(at, man);
            changed = true;
            continue;
        }
        if (it->manual) continue;  // kept already (a partial run's)
        // The run's fresh count becomes what Clear goes back to.
        FrameWindowMark mk = *it;
        mk.hadAuto = true;
        mk.autoWindow = it->window;
        mk.autoSubframe = it->subframe;
        mk.autoCbf = it->cbf;
        mk.window = man.window;
        mk.subframe = man.subframe;
        mk.cbf = man.cbf;
        mk.desynced = false;
        mk.hidden = false;
        mk.unbounded = false;
        mk.manual = true;
        *it = mk;
        changed = true;
    }
    return changed;
}

// GucciBot (2026-10-29): the inputs each message stands on, as a run starts.
// A message holds a place in the results (startIndex, span), and a run can
// measure more or fewer inputs than were there, so the place alone could land
// it on other inputs afterwards.
std::vector<FrameWindowAnalyzer::MessageAnchor> FrameWindowAnalyzer::anchorMessages() const {
    std::vector<MessageAnchor> out;
    int const count = static_cast<int>(m_results.size());
    auto const key = [&](int i) {
        auto const& mk = m_results[static_cast<size_t>(i)];
        return InputKey{mk.frame, mk.player2, mk.release};
    };
    for (auto const& msg : m_messages) {
        MessageAnchor a;
        if (count > 0) {
            int const first = std::clamp(msg.startIndex, 0, count - 1);
            int const last = std::clamp(first + std::max(1, msg.span) - 1, first, count - 1);
            a = {true, key(first), key(last)};
        }
        out.push_back(a);
    }
    return out;
}

// The kept messages, back over the results the run left, on the inputs they
// stood on (or the next measured one, when that input wasn't measured).
void FrameWindowAnalyzer::putBackMessages() {
    m_messages = std::move(m_keptMessages);
    m_keptMessages.clear();
    auto const anchors = std::move(m_keptMessageAnchors);
    m_keptMessageAnchors.clear();
    this->reanchorMessages(anchors);
}

// GucciBot (2026-11-15): the messages back on the inputs `anchors` (from
// anchorMessages, before the results changed) says they stood on. A run
// and a hand edit that adds or removes results (a window typed for an
// unmeasured input, Clear on a typed-only one, Delete this page's windows)
// both need it: a message is a place in the results, and every message after
// the change point moved onto another input, and was saved that way.
void FrameWindowAnalyzer::reanchorMessages(std::vector<MessageAnchor> const& anchors) {
    reanchorIn(m_messages, m_results, anchors);
}

void FrameWindowAnalyzer::reanchorIn(std::vector<FrameWindowMessage>& messages,
                                     std::vector<FrameWindowMark> const& results,
                                     std::vector<MessageAnchor> const& anchors) {
    int const last = std::max(0, static_cast<int>(results.size()) - 1);
    for (size_t i = 0; i < messages.size(); i++) {
        auto& msg = messages[i];
        if (i < anchors.size() && anchors[i].valid && !results.empty()) {
            int const from = resultIndexIn(results, anchors[i].first);
            int const to = resultIndexIn(results, anchors[i].last);
            msg.startIndex = from;
            msg.span = std::max(1, to - from + 1);
        }
        msg.startIndex = std::clamp(msg.startIndex, 0, last);
    }
}

// That input's result, or the first one after it (the last one, when none
// is). The results are in frame order.
int FrameWindowAnalyzer::resultIndexFor(InputKey const& key) const {
    return resultIndexIn(m_results, key);
}

int FrameWindowAnalyzer::resultIndexIn(std::vector<FrameWindowMark> const& results,
                                       InputKey const& key) {
    auto const at = std::lower_bound(
        results.begin(), results.end(), key.frame,
        [](FrameWindowMark const& m, uint32_t f) { return m.frame < f; });
    for (auto it = at; it != results.end() && it->frame == key.frame; ++it)
        if (it->player2 == key.player2 && it->release == key.release)
            return static_cast<int>(it - results.begin());
    int const after = static_cast<int>(at - results.begin());
    return std::min(after, std::max(0, static_cast<int>(results.size()) - 1));
}

FrameWindowAnalyzer::Report FrameWindowAnalyzer::testPlayhead(PlayLayer* pl,
                                                              int count) {
    Report report;

    auto const in = this->playheadInput();
    if (!in.valid) {
        report.message = "No input at or before the playhead.";
        return report;
    }

    bool const releases = m_labelReleases->inner();
    std::vector<uint32_t> frames;
    for (auto const& a : Bot::get()->replaySystem().m_actionAtom.m_actions) {
        if (!isMeasurableInput(a) || a.m_frame > in.frame) continue;
        if (!a.m_holding && !releases) continue;
        frames.push_back(static_cast<uint32_t>(a.m_frame));
    }
    std::sort(frames.begin(), frames.end());

    size_t const back =
        std::min(frames.size(), static_cast<size_t>(std::max(1, count)));
    uint32_t const from = frames[frames.size() - back];

    auto* bot = Bot::get();
    auto& updater = bot->updater();

    Trip trip;
    trip.frame = updater.getFrame();
    trip.record = bot->isRecording();
    trip.paused = updater.isPaused();
    for (auto const& cp : bot->practiceFix().m_savedCheckpoints)
        if (cp.m_frameOffset <= trip.frame)
            trip.checkpoints.push_back(static_cast<uint32_t>(cp.m_frameOffset));
    std::sort(trip.checkpoints.begin(), trip.checkpoints.end());
    trip.checkpoints.erase(
        std::unique(trip.checkpoints.begin(), trip.checkpoints.end()),
        trip.checkpoints.end());

    // Leaving recording disarms intentional death (GucciEngine::setMode).
    // The trip comes back to the recording, so the armed key comes through it:
    // put back here, before startRange saves it and turns it off for the run,
    // and finish() restores it.
    bool const armedCanDie = updater.m_canDie;
    bool const armedInputIsDeath = updater.m_inputIsDeath;
    if (trip.record) bot->setMode(Bot::Mode::Playing);
    if (trip.record) {
        updater.m_canDie = armedCanDie;
        updater.m_inputIsDeath = armedInputIsDeath;
    }

    report = this->startRange(pl, from, in.frame);
    if (!report.ok) {
        if (trip.record) bot->setMode(Bot::Mode::Recording);
        return report;
    }

    m_trip = std::move(trip);
    m_trip.pending = true;
    report.message += fmt::format(" Then back to frame {}.", m_trip.frame);
    return report;
}

float FrameWindowAnalyzer::returnProgress() const {
    if (!m_trip.active || m_trip.frame == 0) return 0.f;
    return std::clamp(static_cast<float>(Bot::get()->updater().getFrame()) /
                          static_cast<float>(m_trip.frame),
                      0.f, 1.f);
}

void FrameWindowAnalyzer::beginTrip() {
    gucci::visual::Meter::get().makeWay();
    auto* bot = Bot::get();
    auto& updater = bot->updater();

    m_trip.active = true;
    m_trip.placed = 0;
    m_trip.expected = bot->practiceFix().m_savedCheckpoints.size();
    m_trip.died = false;
    m_trip.stalled = 0;
    m_trip.trail[0] = bot->trailBuffer().stream(0);
    m_trip.trail[1] = bot->trailBuffer().stream(1);
    m_trip.backstep = updater.m_backwardsStepping;

    updater.m_backwardsStepping = false;
    // Nor for Prevent death's sake (GucciUpdater::keepsStepBacks).
    updater.m_holdStepBackStore = true;
    updater.setPaused(true);
    updater.m_predicting = true;
    this->muteAudio();

    m_tripTitle.clear();
    m_tripDetail.clear();

    log::info("[fw][return] to frame {} with {} checkpoint(s), record={}",
              m_trip.frame, m_trip.checkpoints.size(), m_trip.record);
}

void FrameWindowAnalyzer::stepTrip(PlayLayer* pl) {
    if (!pl) {
        this->endTrip(nullptr, false, "", "");
        return;
    }
    if (pl->m_isPaused) return;

    auto* bot = Bot::get();
    auto& updater = bot->updater();
    auto& saved = bot->practiceFix().m_savedCheckpoints;
    // Silicate's m_maxStoredFrames; ours is the Back Step Count setting.
    uint32_t const kept = updater.m_maxBackstepFrames;
    auto const deadline =
        Clock::now() + std::chrono::milliseconds(TRIP_BUDGET_MS);

    while (Clock::now() < deadline) {
        uint32_t const now = updater.getFrame();

        for (size_t n = saved.size(); n > m_trip.expected; n--)
            pl->removeCheckpoint(false);

        auto& cps = m_trip.checkpoints;
        while (m_trip.placed < cps.size() && cps[m_trip.placed] <= now) {
            if (cps[m_trip.placed] == now) {
                pl->markCheckpoint();
                m_trip.expected = saved.size();
            }
            m_trip.placed++;
        }

        if (now >= m_trip.frame) {
            std::string detail = fmt::format("frame {}", now);
            if (!cps.empty())
                detail += fmt::format(", {} checkpoint{}", cps.size(),
                                      cps.size() == 1 ? "" : "s");
            if (m_trip.record) detail += ", recording";
            this->endTrip(pl, true, "Back where you were", detail);
            return;
        }

        if (now + kept >= m_trip.frame) {
            if (m_trip.backstep)
                updater.m_backwardsStepping = true;
            updater.m_holdStepBackStore = false;
        }

        updater.stepOnce();
        cocos2d::CCScheduler::get()->update(updater.nextTickDt());

        if (m_trip.died || pl->m_playerDied) {
            this->endTrip(
                pl, false, "Couldn't get back",
                fmt::format("The macro dies at frame {} before {}. Left "
                            "paused in playback.",
                            updater.getFrame(), m_trip.frame));
            return;
        }

        if (updater.getFrame() == now && ++m_trip.stalled > TRIP_STALL_STEPS) {
            this->endTrip(
                pl, false, "Couldn't get back",
                fmt::format("The level stopped moving at frame {}. Left "
                            "paused in playback.",
                            now));
            return;
        }
        if (updater.getFrame() != now) m_trip.stalled = 0;
    }
}

void FrameWindowAnalyzer::endTrip(PlayLayer* pl, bool arrived,
                                  std::string title, std::string detail) {
    auto* bot = Bot::get();
    auto& updater = bot->updater();

    updater.m_backwardsStepping = m_trip.backstep;
    updater.m_holdStepBackStore = false;
    updater.m_predicting = false;
    this->unmuteAudio();
    bot->trailBuffer().loadSamples(m_trip.trail[0], m_trip.trail[1]);

    if (arrived || !pl) {
        if (m_trip.record) bot->setMode(Bot::Mode::Recording);
    } else if (m_trip.record) {
        // Left in playback: the armed key the trip carried for the recording
        // (testPlayhead above) has no recording to go back to. Disarmed, as any
        // other way out of recording does (GucciEngine::setMode), so the next
        // playback reset doesn't take the intentional-death path.
        updater.m_canDie = false;
        updater.m_inputIsDeath = false;
    }
    updater.setPaused(arrived ? m_trip.paused : true);

    log::info("[fw][return] {} at frame {}: {}",
              arrived ? "arrived" : "stopped", updater.getFrame(), detail);

    m_tripTitle = std::move(title);
    m_tripDetail = std::move(detail);
    m_tripOk = arrived;
    m_tripNoteAt = Clock::now();
    m_trip = {};
}

void FrameWindowAnalyzer::stopReturn() {
    if (!m_trip.active) return;
    this->endTrip(PlayLayer::get(), false, "Stopped on the way back",
                  fmt::format("Frame {}. Still in playback so the macro "
                              "isn't cut.",
                              Bot::get()->updater().getFrame()));
}

void FrameWindowAnalyzer::updateTripLabel(PlayLayer* pl) {
    if (!pl->m_uiLayer) return;
    auto* node = pl->m_uiLayer->getChildByID("framewindow-return"_spr);

    double const age =
        std::chrono::duration<double>(Clock::now() - m_tripNoteAt).count();
    bool const note = !m_tripTitle.empty() && age < TRIP_NOTE_SECONDS;

    if (!m_trip.active && !note) {
        if (node) node->removeFromParent();
        m_tripTitle.clear();
        return;
    }

    if (!node) {
        node = cocos2d::CCNode::create();
        node->setID("framewindow-return"_spr);
        pl->m_uiLayer->addChild(node, 10000);

        auto* title = cocos2d::CCLabelBMFont::create("", "bigFont.fnt");
        title->setID("title");
        title->setScale(0.55f);
        node->addChild(title);

        auto* detail = cocos2d::CCLabelBMFont::create("", "chatFont.fnt");
        detail->setID("detail");
        detail->setScale(0.75f);
        detail->setPositionY(-20.f);
        node->addChild(detail);
    }

    auto const win = cocos2d::CCDirector::sharedDirector()->getWinSize();
    node->setPosition({win.width / 2.f, win.height * 0.78f});

    auto* title = typeinfo_cast<cocos2d::CCLabelBMFont*>(
        node->getChildByID("title"));
    auto* detail = typeinfo_cast<cocos2d::CCLabelBMFont*>(
        node->getChildByID("detail"));
    if (!title || !detail) return;

    std::string top = m_tripTitle;
    std::string bottom = m_tripDetail;
    cocos2d::ccColor3B color =
        m_tripOk ? cocos2d::ccColor3B{140, 255, 140}
                 : cocos2d::ccColor3B{255, 120, 120};
    GLubyte opacity = 255;

    if (m_trip.active) {
        top = "Taking you back";
        bottom = fmt::format("frame {} / {}",
                             Bot::get()->updater().getFrame(), m_trip.frame);
        if (!m_trip.checkpoints.empty())
            bottom += fmt::format("    checkpoints {} / {}", m_trip.placed,
                                  m_trip.checkpoints.size());
        color = {255, 255, 255};
    } else if (double const left = TRIP_NOTE_SECONDS - age; left < 0.6) {
        opacity = static_cast<GLubyte>(std::max(0.0, left / 0.6) * 255.0);
    }

    if (top != title->getString()) title->setString(top.c_str());
    if (bottom != detail->getString()) detail->setString(bottom.c_str());
    title->setColor(color);
    title->setOpacity(opacity);
    detail->setOpacity(opacity);
}

// anticroom registers change-callbacks on m_labelWindow / m_labelApply /
// m_labelTest here, which is how anticroom's own settings UI triggers a label or a test.
// GucciBot's menu is immediate-mode ImGui and calls applyLabel() and
// testPlayhead() straight from its own buttons (ui/pages/calculate.cpp), so
// there is nothing to register.

// GucciBot (2026-11-17): analysis/ac/fw_file.hpp, for the Trainer's lane.
#include "analysis/ac/fw_file.hpp"

bool gucci::fwfile::readWindows(std::filesystem::path const& path, std::vector<Window>& out, double& tps) {
    out.clear();
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return false;
    std::ifstream fd(path);
    if (!fd) return false;
    std::string data((std::istreambuf_iterator<char>(fd)), std::istreambuf_iterator<char>());
    ::fwstore::StoredResults in;
    if (!::fwstore::fromJson(data, in)) return false;
    tps = in.tps > 0.0 ? in.tps : 240.0;
    out.reserve(in.marks.size());
    for (auto const& m : in.marks) {
        Window w;
        w.frame = m.frame;
        w.player2 = m.player2;
        w.release = m.release;
        w.window = m.window;
        w.subframe = m.subframe;
        w.cbf = m.cbf;
        w.low = m.low;
        w.high = m.high;
        w.unbounded = m.unbounded;
        w.hidden = m.hidden;
        w.desynced = m.desynced;
        w.manual = m.manual;
        out.push_back(w);
    }
    return true;
}
