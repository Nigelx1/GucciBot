#include "pathfinder.hpp"

#include <Geode/Geode.hpp>

#include <algorithm>
#include <cmath>
#include <climits>
#include <cstdarg>
#include <cstdio>
#include <iterator>

#include "absense/compat/bot.hpp"
#include "absense/compat/bot.hpp"
#include "absense/compat/bot.hpp"
#include "absense/compat/bot.hpp"
#include "absense/compat/bot.hpp"
#include "absense/compat/devlog.hpp"
#include "absense/glue.hpp"
#include "absense/pathfinder/search_view.hpp"
#include "absense/gpu/client.hpp"
#include "absense/route/planner.hpp"
#include "absense/world/world.hpp"
#include "absense/compat/modal.hpp"
#include "core/runaway.hpp"
#include "legacy/game.hpp"
#include "ui/ui.hpp"
#include "tools/click_rules_saved.hpp"

#include <string_view>

using namespace geode::prelude;

// The name the last result was saved under, and the level it was found on
// (saveResult). The Macro tab keeps that name afterwards, so it is not the
// user's: on another level it would have every later result written over the
// first one's file - two ToE2 runs went into "Deadlocked 2.brrr" over the
// Deadlocked path that had replayed to 100%.
static std::string g_resultName;
static std::string g_resultLevel;

// The macro's own name, if the user gave it one for this level.
static std::string userMacroName(PlayLayer* pl) {
    auto* gb = gucci::GucciEngine::get();
    std::string name = gb->replayName;
    if (!name.empty() && name == g_resultName && pl && pl->m_level &&
        std::string(pl->m_level->m_levelName) != g_resultLevel)
        return {};
    return name;
}

// Where a found path is written. Absense wrote .slc files to a folder of its
// own; here it goes where GucciBot's macros live and is named as the classic
// Pathfinder names its result: the macro's own name if the user gave it
// one, otherwise the level's name made safe for a file name, in the current
// theme's format. `suffix` goes on the end of the name ("" or " furthest").
static std::filesystem::path gucciMacroPath(PlayLayer* pl, const std::string& suffix, std::string& nameOut) {
    auto* gb = gucci::GucciEngine::get();
    std::string base = userMacroName(pl);
    if (base.empty()) {
        if (pl && pl->m_level) {
            static constexpr std::string_view kIllegal = "\\/:*?\"<>|";
            for (char c : std::string(pl->m_level->m_levelName)) {
                if ((unsigned char)c < 0x20 || kIllegal.find(c) != std::string_view::npos) continue;
                base += c;
            }
            // Windows does not keep trailing dots or spaces.
            while (!base.empty() && (base.back() == ' ' || base.back() == '.')) base.pop_back();
            const size_t first = base.find_first_not_of(' ');
            base = first == std::string::npos ? std::string() : base.substr(first);
        }
        if (base.empty()) base = "pathfinder";
    }
    nameOut = base + suffix;
    return gb->getReplayDir() / gucci::pathFromUtf8(nameOut + gucci::ui::macroExtension());
}

namespace {

constexpr int kMinHorizon = 24;
constexpr int kMaxHorizon = 4000;
// However short the look-ahead is set, a decision is judged over at least
// this much time: a cube's jump alone lasts about 70 ticks at 240 TPS, so a
// shorter one commits to jumps whose landing it never sees (0.375 s on
// Slaughterhouse: the jump was approved as "survives the whole horizon" and
// the spike it dies on sat exactly one horizon later).
constexpr double kMinLookahead = 0.75;
// Fixed, not settings: four seconds of look-ahead per decision, a repair may
// resume up to three seconds before the dead end, and a slice takes this much
// of every frame (as much as it can while the game still draws and the stop
// key still answers - the search runs at about 95% of wall clock).
constexpr double kLookahead = 4.0;
// GucciBot (step 3): the calm gap of a route leg (see calmTicks).
constexpr double kCalmSeconds = 0.033;
// GucciBot (docs/ROUTE_ENGINE_PLAN.md step 5): what one leg of a route drive,
// one option of the next gate, may simulate - steps at 240 TPS, scaled with
// the tick rate so a leg covers the same stretch of level at any rate. Nigel's
// speed test put a simulated tick at 1.5-3.4 us, so this is 100-200 ms of
// simulating (the states' snapshots on top), in slices. Steps, not time, so
// the same leg comes out the same on every run; the clock over all of a leg's
// slices is only a safety stop, well past what the steps take.
constexpr int kDriveLegSteps = 60000;
constexpr double kDriveLegSafetyMs = 6000.0;
// GucciBot (2026-10-23): how far past a repaired dead end a rescue leg's gate
// is (see beginRescueLeg): two blocks, so a way in has got clear of what killed
// the player there, not just up to it.
constexpr float kRescuePast = 60.0f;
// GucciBot (BLOODBATH2.md, 2026-11-01): a rescue leg's height share for a copy
// that flies on presses (Trajectory::LegGoal::cellY): every 10 units of height
// and each way of going keep a share of its cap, so the phase of a UFO's arcs
// set up hundreds of ticks before a wall survives the cut.
constexpr float kLegCellY = 10.0f;
// Nigel (2026-10-22, answer 3 in docs/ROUTE_ENGINE_PLAN.md): five minutes on
// one spot - the best tick not moving on - and the run stops and says where.
// On the wall clock, this is the rule with the test switch pf_stuck_work off.
constexpr double kStuckSeconds = 300.0;
// GucciBot (2026-11-17, pf3 lane; pf_stuck_work, on by default): the same
// rule counted in the search's own work, not in time: this many decisions
// begun in a row (m_stats.decisions: each decision and each stop of a walk
// back) without the best tick moving on. The search's decisions mostly come
// out the same on any PC (its budgets are steps, not time: Base After Base
// made 194 decisions and 47419 simulations in 133 s, 150 s and 215 s on three
// runs), so a run's stop depends far less on the PC than a clock's. Not fully:
// GRIEF's runs still split two ways in ticks 17133-17812 (11-17/11-18, cause
// not pinned down), and the backstop below is a clock. A clock did: GRIEF
// needs the same 30 decisions to get past tick 12126, 62 past 15868 and 69-70
// past 18709 on every run, but those took 109-468 s, 138-550 s and 256-417 s
// of wall clock with the PC's load, and the five-minute rule (the wall clock,
// then thinking plus level time played from 11-15) stopped 12 runs at those
// three spots, 10 of them 2 to 41 decisions short of what the others needed
// there. Measured in every lane's logs (199 runs, 11-15..11-17): the most any
// run needed before getting further was 200 (Polargeist at tick 10738, where
// another run had been stopped by the clock), then 173 (Forest Temple at tick
// 17016) and 144 (GRIEF's two-player cube part after its fork jump); at GRIEF's 18709, 68-70, and the two runs stopped there after 94 and
// 97 on a longer way were still going. Runs stopped where that build got no
// further at all ended at 85-148 decisions (Forest Temple before the fork
// jump, 10 runs; 244-615 in 4 more on test switches), 118 (GRIEF's 71.22%
// wall before the dual-portal rule), 253-312 (Geometrical Dominator, Cold
// Sweat, a Bloodbath GPU test). 300 is 4.3 times what 18709 takes and 1.5
// times the most any run has needed. The cost: a truly stuck run gets about
// 2.5 times the old rule's work. Measured (11-17, loaded PC): Forest Temple
// with the fork jump off stopped at its old wall after 300 decisions, 18.6
// minutes of wall clock after it first died there, where the clock rule took
// 5-10; at their pace GRIEF's old 71.22% wall would take about 14 (the runs
// at 253-312 about as long as before). The tick-1 walks of Society and
// Cortex Break (23000 and 9000 cheap stops in five minutes) end in seconds.
constexpr uint64_t kStuckDecisions = 300;
// ... and one wall-clock backstop, so nothing can run forever (a restore that
// never arrives, a decision that never ends): 60 minutes on the wall clock
// without the best tick moving on, whatever the work. Not the old 20 minutes:
// GRIEF's 18709 stall took up to 491 s on a loaded PC, and one decision can
// take long too: the two-player decision at GRIEF's tick 27810 (two passes,
// one count in m_stats.decisions) took 1537 s in gr_ln (847.7 + 689.2), 705 s
// in fd3 (271 + 434) and 283-486 s on 11-18. A 20-minute "no decision begun"
// backstop was tried in the lane and dropped in review (11-18) for that
// reason: it would have cut gr_ln's route to 100%.
constexpr double kStuckWallSeconds = 3600.0;
// A stall that ends after this many decisions is logged (with its decisions
// and wall clock), so later runs show how close a stall came to the rule.
constexpr uint64_t kStuckLogDecisions = 50;
// GucciBot (2026-11-19, orbs lane): the stuck rule's backup plan (Nigel: "go
// for it, but as a backup plan instead of a switch"). Where the stuck rule
// would end a run, the search's look-ahead starts clicking the orbs its copy
// touches (evaluateOrbs) and it walks back again, once a run (engageOrbBackup).
// RobsVault's Deadlocked (77240630) stops at 51.59% because its way on is a
// robot jump timed onto a green orb and then three orb clicks in a row: the
// ideas press an orb only when a tap or hold pattern happens to land in its
// window, so a jump that sets the orbs up looks no better than one that does
// not (lanes/sweep1119/DEADLOCKED_ORB.md). The look-ahead's bounds, so the
// extra runs stay a few times a decision's own:
//  - orbs tried in a row, one after another, on an idea judged over its whole
//    look (kOrbContacts) or on the Rest stage's first cheap look (kOrbScreen-);
//  - ticks of one contact tried (spread over it: a gravity orb's flip lands
//    elsewhere at each);
//  - extra runs an idea may make, and a decision.
constexpr int kOrbContacts = 4;
constexpr int kOrbTries = 4;
constexpr int kOrbIdeaRuns = kOrbContacts * kOrbTries;
constexpr int kOrbScreenContacts = 2;
constexpr int kOrbScreenTries = 3;
constexpr int kOrbScreenRuns = kOrbScreenContacts * kOrbScreenTries;
constexpr int kOrbDecisionRuns = 3000;
// ... and how many decisions in a run log the clicks they play.
constexpr uint64_t kOrbPlayedLines = 200;
// GucciBot (2026-11-15, pf2 lane; pf_start_stop): how many times a spot whose
// floor is the search's own start, with no stored frame before it, may fail
// before the run stops (see escalate), and how close to the start the death
// must be: a quarter of a second, so only a death the search has almost no
// ticks to answer stops the run (Society tick 1, Desideration tick 3, Cortex
// Break tick 37). A harder part later in the level's first seconds keeps
// walking as before: its later walks still try new random ideas (the seed
// takes the visit count), so it can still be found.
constexpr int kStartStopLevel = 8;
constexpr double kStartStopSeconds = 0.25;
constexpr double kBackSeconds = 3.0;
// The most a slice may take while the game is frozen and the search is the
// only thing running. Not 100: with the game costing about 1.5 ms a frame a
// 33 ms slice still gives the search 96% of the wall clock (a 100 ms one
// gives 98.5%), so the last 67 ms buy 2% more searching and cost 20 frames a
// second of a page the user is reading. The "time per frame" setting
// overrides it; this is only the fallback.
constexpr double kFrameBudgetMs = 33.0;
// While the plan is playing for real (m_live) the game must keep real speed,
// so a slice never takes more than this much of a frame at the target rate.
constexpr double kLiveFrameShare = 0.5;
// Never cut a slice below this: under it the search makes no progress at all.
constexpr double kMinBudgetMs = 2.0;
// GucciBot (2026-11-16, pf2 lane; pf_frozen_long): while frozen, a slice of up
// to this many times the game's own frame cost, never longer than the second
// constant (the frozen screen still redraws about five times a second then).
constexpr double kFrozenLongShare = 4.0;
constexpr double kFrozenLongMaxMs = 200.0;
// GucciBot (2026-11-16, pf2 lane; pf_probe_real): a kept start's best idea that
// dies within this much of the start (a quarter second) on an object the copy
// can't be sure of, while the start could not put its moving objects back, is
// looked at again in the real game - at most this many stops per spot.
constexpr double kProbeRealSeconds = 0.25;
constexpr int kProbeRealPerSpot = 3;
// GucciBot (2026-11-16, pf2 lane; pf_fork_jump): the forks kept, how far before
// a fork's crossing the jump lands (a second: room to line up into the portal),
// how far from the player's y a portal still counts as one the path could have
// taken, and how many jumps a spot and a run may make.
constexpr size_t kMaxForks = 8;
constexpr double kForkLeadSeconds = 1.0;
constexpr float kForkReachY = 240.0f;
constexpr int kForkJumpsPerSpot = 3;
constexpr int kForkJumpsPerRun = 6;
// GucciBot (2026-11-17, pf3 lane; pf_fork_dual, review): the early jump to a
// portal stacked on a dual portal (escalate, level 1 of a spot) goes back at
// most this far before the dead end (GRIEF's was 12.3 s), and a run may make
// at most this many of them, so they can't use up the run's jumps that the
// floor's own fork jump (pf_fork_jump) needs.
constexpr double kForkDualReachSeconds = 20.0;
constexpr int kForkDualJumpsPerRun = 3;
// GucciBot (2026-11-16, pf3 lane; pf_fork_dual): how many times the drive leg's 6 s safety the drive into a
// portal stacked on a dual portal may take (its steps, doubled, are what stop it).
constexpr double kForkDualLegClock = 12.0;
constexpr float kForkWatchX = 600.0f;  // GucciBot (pf3 lane; log only): how far either side of a fork its crossings are logged
// GucciBot (2026-11-16, pf3 lane; pf_fork_jump): how close in x a speed
// portal and a mode portal are to count as one gate (Forest Temple's robot
// portal at x 19317 and its 1x speed portal at 19315), and how much of their
// bands must overlap for the drive to aim at both.
constexpr float kForkStackX = 30.0f;
constexpr float kForkStackMinBand = 10.0f;
// What one round on the graphics card is sized from. Fixed on purpose: the
// pacing budget must never reach the decisions, or changing how the work is
// spread over frames would change which ideas get scored. This is what
// m_budgetMs * 0.5 already clamped to in 78% of frames.
constexpr double kGpuTargetMs = 20.0;
// How far back a repair can still check its work: an idea at a stop is run
// as far as the spot being repaired, up to this long. Going back further
// than this is pointless - the ideas there cannot see the spot at all, so
// they are approved on "survives the horizon" and walk into it again.
constexpr double kMaxRepairSeconds = 6.0;
// A spot every stop has failed at widens (AbsensePathfinder::escalate): the floor,
// the start and a repair's horizon may reach a second further back per level,
// never more than this before the death - going back stays local. It stays
// inside what keepStart() and the stored frames keep, so a widened floor
// still has a kept start to probe from instead of going back for real.
constexpr double kMaxWidenSeconds = 2.0 * kBackSeconds + kLookahead;  // 10 s (keepStart and the stored frames keep this much and 64 ticks)
// How far (units) the real player may drift from the simulated plan before
// the search thinks again, and how many ticks it plays at least in between.
constexpr float kDivergence = 1.0f;
constexpr uint64_t kMinTicksBetweenReplans = 8;
// Real deaths around one spot before the spot widens (see escalate), and how
// many other ideas are tried from the same stop before the next stop back.
constexpr int kMaxFailsPerSpot = 60;
constexpr int kRetriesPerStop = 3;
// A retry from the same stop only makes sense when the stop is far enough
// before the death for a different idea to change the outcome.
constexpr double kMinRetryDistance = 8.0;
// Simulated ticks one branching search may spend per decision, by effort,
// and how many a decision simulates per slice before letting the frame go
// on (the frame loop calls again while it has time).
constexpr int kSearchBudget[3] = {40000, 100000, 160000};
// A search runs this many ticks between looks at the clock.
constexpr int kSearchStep = 200;
// A frame for going back is stored every this many ticks (x the TPS scale);
// the ticks in between are stepped again from the history. Kept states
// (anchors) are at least this far apart.
constexpr int kStoreEvery = 8;
constexpr int kAnchorEveryMin = 240;

double secondsSince(const std::chrono::steady_clock::time_point& t) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}

// GucciBot (docs/ROUTE_ENGINE_PLAN.md step 5): how fast the path played
// clicks, for the stop line - from the inputs committed on it, each press and
// each hold that starts without one (applyInput presses for those), over the
// whole path and in its busiest second. The button before the first tick is
// not kept: that tick counts only its presses.
struct ClickRate {
    int clicks = 0;
    double seconds = 0.0;  // of play
    int busiest = 0;       // the most in any one second of it
    int busiestFrom = 0;   // GucciBot (2026-10-23): the path's tick that second begins at
};

ClickRate clickRate(const std::vector<TickInput>& history, double tps) {
    ClickRate out;
    if (history.empty() || tps <= 0.0) return out;
    out.seconds = (double)history.size() / tps;
    const size_t window = std::max<size_t>(1, (size_t)std::lround(tps));
    std::vector<int> per(history.size(), 0);
    for (size_t i = 0; i < history.size(); i++) {
        const TickInput& in = history[i];
        int n = in.presses;
        if (n == 0 && in.held && i > 0 && !history[i - 1].held) n = 1;
        per[i] = n;
        out.clicks += n;
    }
    int inWindow = 0;
    for (size_t i = 0; i < per.size(); i++) {
        inWindow += per[i];
        if (i >= window) inWindow -= per[i - window];
        if (inWindow > out.busiest) {
            out.busiest = inWindow;
            out.busiestFrom = (int)(i + 1 >= window ? i + 1 - window : 0);
        }
    }
    return out;
}

// The first cheap look every idea gets before the few that survive it are run
// over the whole horizon. An eighth of the plain look-ahead, not an eighth of
// the horizon: a repair widens the horizon to as much as kMaxRepairSeconds so
// the bar can reach the spot being repaired, and that widening used to widen
// this screen with it. At 2000 TPS a repair screened eleven hundred ideas over
// 1500 ticks each - 1.7 million simulated ticks - to answer the one question
// the screen asks, which is which of them die at once.
int screenTicks(int horizon) { return std::max(96, std::min(horizon, kMaxHorizon) / 8); }

}  // namespace

AbsensePathfinder::AbsensePathfinder() : m_rng(std::random_device{}()) {}

// ------------------------------------------------------------- helpers

void AbsensePathfinder::log(const char* fmt, ...) {
    if (!devlog::on(devlog::Cat::AbsensePathfinder)) return;
    char buf[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    devlog::log(devlog::Cat::AbsensePathfinder, buf);
}

bool AbsensePathfinder::levelReady() const {
    auto* pl = PlayLayer::get();
    return pl && pl->m_player1 && !pl->m_hasCompletedLevel;
}

// GD's end animation has the player: the level is beaten, and the player is
// locked and can't die or take an input any more.
bool AbsensePathfinder::endAnimationHasPlayer() const {
    auto* pl = PlayLayer::get();
    return pl && pl->m_levelEndAnimationStarted && pl->m_player1 && pl->m_player1->m_isLocked;
}

uint64_t AbsensePathfinder::currentTick() const { return Bot::get()->updater().getFrame(); }

float AbsensePathfinder::levelLength() const {
    auto* pl = PlayLayer::get();
    return pl ? pl->m_levelLength : 0.0f;
}

float AbsensePathfinder::playerX() const {
    auto* pl = PlayLayer::get();
    return (pl && pl->m_player1) ? pl->m_player1->getPositionX() : 0.0f;
}

bool AbsensePathfinder::playerHeld(bool player2) const {
    auto* pl = PlayLayer::get();
    PlayerObject* p = pl ? (player2 ? pl->m_player2 : pl->m_player1) : nullptr;
    if (!p) return false;
    auto& held = p->m_holdingButtons;
    auto it = held.find(static_cast<int>(PlayerButton::Jump));
    return it != held.end() && it->second;
}

bool AbsensePathfinder::separateNow() const {
    auto* pl = PlayLayer::get();
    return pl && Bot::get()->trajectory().separateControls(pl);
}

RunResult AbsensePathfinder::runFor(const Decision& d, std::span<const TickInput> inputs, int ticks, std::vector<TraceSample>* trace,
                             bool eitherDeath) {
    auto* pl = PlayLayer::get();
    if (!pl) return {};
    const auto play = [&](int n) {
        if (!d.pair) return Bot::get()->trajectory().run(pl, true, inputs, n, d.held, trace);
        return Bot::get()->trajectory().run(pl, !d.player2, inputs, n, d.held, trace, d.other, d.otherHeld, eitherDeath);
    };
    if (!m_clicks.on()) return play(ticks);
    // GucciBot (2026-12-29): clicking like a person: a click no finger could
    // make ends the run there, like a death.
    const auto& history = d.pair && d.player2 ? m_history2 : m_history;
    const int legal = (int)gucci::clicks::legal(m_clicks, playedBefore(d), [&](size_t i) { return history[i].held; },
                                                d.held, inputs.data(), std::min((size_t)std::max(0, ticks), inputs.size()));
    if (legal >= std::min(ticks, (int)inputs.size())) return play(ticks);
    RunResult r = play(std::max(1, legal));
    if (r.complete || (r.died && r.survived < legal)) return r;
    r.survived = std::min(r.survived, legal);
    r.died = true;
    return r;
}

size_t AbsensePathfinder::playedBefore(const Decision& d) const {
    const auto& history = d.pair && d.player2 ? m_history2 : m_history;
    const size_t ticks = d.tick > m_stats.startTick ? (size_t)(d.tick - m_stats.startTick) : 0;
    return std::min(ticks, history.size());
}

void AbsensePathfinder::byHand(Candidate& c, bool held) const {
    const auto& history = m_decision.pair && m_decision.player2 ? m_history2 : m_history;
    gucci::clicks::byHand(m_clicks, playedBefore(m_decision), [&](size_t i) { return history[i].held; }, held, c.inputs);
}

uint64_t AbsensePathfinder::hashPrefix(const std::vector<TickInput>& inputs, int length) {
    uint64_t h = 1469598103934665603ull;
    const int n = std::min<int>(length, (int)inputs.size());
    for (int i = 0; i < n; i++) {
        h ^= (uint64_t)inputs[(size_t)i].presses * 3u + (inputs[(size_t)i].held ? 1u : 0u);
        h *= 1099511628211ull;
    }
    return h ^ (uint64_t)n;
}

bool AbsensePathfinder::isTabu(uint64_t tick, const std::vector<TickInput>& inputs, bool player2) const {
    auto it = m_tabu.find(tick);
    if (it == m_tabu.end()) return false;
    // How often this stop has been looked at (every probe counts one).
    uint32_t visits = 0;
    if (auto v = m_visits.find(tick); v != m_visits.end()) visits = v->second;
    for (const Tabu& t : it->second) {
        if (t.length <= 0 || t.length > (int)inputs.size()) continue;
        if (!t.pair) {
            if (!player2 && hashPrefix(inputs, t.length) == t.hash) return true;  // player 1's own dead end
            continue;
        }
        if (!player2) {
            // The pair's dead end: player 1 may repeat its part the first time
            // round (it may well have been player 2's fault). Once this stop
            // has been come back to, player 1 has to change too, or a dead end
            // that was its fault could never be got round here.
            if (visits > 1 && hashPrefix(inputs, t.length) == t.hash) return true;
            continue;
        }
        // Player 2, with player 1's choice fixed: the pair that led nowhere.
        if (t.length <= (int)m_pairChosen1.size() && hashPrefix(m_pairChosen1, t.length) == t.hash &&
            hashPrefix(inputs, t.length) == t.hash2)
            return true;
    }
    return false;
}

// ------------------------------------------------------------ lifecycle

bool AbsensePathfinder::start() {
    auto* bot = Bot::get();
    auto* pl = PlayLayer::get();
    m_stats = Stats{};
    world::g_upkeep = world::Upkeep{};  // logged at the stop
    world::g_pendingCheck = world::PendingCheck{};  // (with it)
    // Per run (step 1): the log caps, the route-search reason, and the card's
    // random pools, so a run repeats whatever ran before it in the session.
    m_spikeLines = 0;
    m_spikePassLines = 0;
    m_spikeInPass = false;
    m_routeWhy.clear();
    m_routeWhyCount = 0;
    m_driveWhy.clear();
    m_driveWhyCount = 0;
    m_driveCrossTick = UINT64_MAX;
    m_driveCrossX = 0.0f;
    m_gpuSeed = 0;
    if (!pl || !pl->m_player1) {
        m_stats.message = "Open a level first.";
        return false;
    }
    if (gucci::legacy::on()) {  // its copies of the player move by GD's own physics
        m_stats.message = "It doesn't know the 2.1 physics: turn them off on the Hacks page first.";
        return false;
    }
    if (!pl->m_started) {
        m_stats.message = "Start playing the level first (the pathfinder picks up from the current tick).";
        return false;
    }
    if (pl->m_isPaused) {
        m_stats.message = "Close the pause menu first.";
        return false;
    }
    if (pl->m_hasCompletedLevel) {
        m_stats.message = "The level is already complete.";
        return false;
    }
    // Started on a dead player it has no tick to go forward from and none
    // before the start to go back to, and decided the same tick forever.
    if (pl->m_player1->m_isDead || (pl->m_gameState.m_isDualMode && pl->m_player2 && pl->m_player2->m_isDead)) {
        m_stats.message = "Wait for the respawn first.";
        return false;
    }
    if (!bot->trajectory().exists()) {
        m_stats.message = "The simulation is not ready for this level.";
        return false;
    }
    if (Renderer::get()->isRecording()) {
        m_stats.message = "Not while rendering.";
        return false;
    }

    auto& updater = bot->updater();
    auto& pf = bot->practiceFix();
    auto& rs = bot->replaySystem();

    // Remember what to put back.
    m_savedPaused = updater.m_paused;
    m_savedBackstep = updater.m_backwardsStepping;
    m_savedLockDelta = updater.m_lockDelta;
    m_savedStoredFrames = Bot::get()->updater().m_maxBackstepFrames;
    m_savedMode = (int)gucci::GucciEngine::get()->mode;  // GucciBot keeps the mode on the engine

    // Record from here: whatever the replay had after this tick goes.
    // GucciBot (2026-10-23): no macro is an idea any more - Absense's "human"
    // idea played the loaded macro (of any level) and seeded runs counted as
    // cold; the pathfinder has to beat levels nobody has a macro for.
    const uint64_t tick = currentTick();
    if (!bot->isRecording()) {
        // Silicate labels an input with the frame counter before its tick;
        // GucciBot one later (getFrame() + 1). "Everything from tick t on" is
        // clipActions(t) there and clipFrom(t + 1) here.
        rs.m_actionAtom.clipFrom((uint32_t)tick + 1);
        // GucciBot (2026-10-23): started before the loaded macro's first
        // input (the level start), none of its clicks is left, and its frame
        // windows would be saved with the search's macro (saveResult,
        // saveFurthest).
        if (rs.m_actionAtom.empty())
            gucci::GucciEngine::get()->forgetMacroWindows();
        // GucciBot (2026-11-16): nothing of the loaded macro left, or it was
        // another level's: the result is a macro of its own, not that file's,
        // and saving it keeps both (saveResult; Save asks).
        // GucciBot (2026-12-22): its run is this attempt, with this attempt's
        // start and random numbers, not the loaded macro's.
        if (rs.m_actionAtom.empty()) {
            rs.m_savedFrom.clear();
            rs.takeRunningAttempt(PlayLayer::get());
            // GucciBot (2026-12-27): at the rate the game runs at now, the one
            // this attempt was played at so far. Leaving playback puts back the
            // one from before it: the search went on at that, and its macro
            // said the other (beginResumeRecording does this too).
            gucci::GucciEngine::get()->userTpsSaved = 0.0;
        } else if (auto* pl = PlayLayer::get(); pl && pl->m_level)
            rs.forgetSourceIfOtherLevel(pl->m_level->m_levelName);
        rs.m_inputIndex = rs.m_actionAtom.length();
        bot->setMode(Bot::Mode::Recording);
    }
    updater.m_backwardsStepping = true;
    (void)0;  /* notifyChange: GucciBot's fields are plain */
    if (!updater.m_lockDelta) {
        updater.m_lockDelta = true;
        (void)0;  /* notifyChange: GucciBot's fields are plain */
    }
    // Going back uses the stored frames: keep enough to reach the limit
    // (and one more window beyond it) without touching the kept states. A
    // frame is stored every few ticks while the search runs (a checkpoint
    // per tick is what made big levels crawl); the ticks in between are
    // stepped again from the history.
    m_savedStoreEvery = pf.m_storeEvery;
    {
        const auto& cfg = SLSettings::get()->pathfinder;
        const double tps = updater.getTps();
        const double scale = std::max(1.0, tps / 240.0);
        pf.m_storeEvery = (uint32_t)std::max(1.0, std::round(kStoreEvery * scale));
        const double limit = kBackSeconds * tps;
        const double ticks = std::clamp(limit * 2.0 + kLookahead * tps + 64.0, 600.0, 20000.0);
        // Exactly as many as the limit going back can use: every one is a
        // full game checkpoint, and 1500 of them on a big level is more than
        // a gigabyte of memory and a stall on every frame.
        const uint32_t want = (uint32_t)(ticks / pf.m_storeEvery) + 16;
        if (Bot::get()->updater().m_maxBackstepFrames != want) {
            Bot::get()->updater().m_maxBackstepFrames = want;
            (void)0;  /* notifyChange: GucciBot's fields are plain */
        }
    }
    updater.setPaused(true);
    if (updater.m_paused != m_savedPaused) (void)0;  /* notifyChange: GucciBot's fields are plain */
    // An intentional death would be recorded as a Death action on the way
    // back; the search never wants that.
    if (updater.m_canDie) {
        updater.m_canDie = false;
        (void)0;  /* notifyChange: GucciBot's fields are plain */
    }

    m_history.clear();
    m_history2.clear();
    m_historyPair.clear();
    m_plan.clear();
    m_plan2.clear();
    m_planIndex = 0;
    m_decision = Decision{};
    m_pairSecondPass = false;
    m_tabu.clear();
    m_visits.clear();
    m_played.clear();
    releaseAnchors();
    m_bestActions = rs.m_actionAtom.m_actions;
    m_repair = Repair{};
    m_lastResume = LastResume{};
    m_traps.clear();
    m_routeChoices.clear();
    m_forceRouteAt = UINT64_MAX;
    m_forks.clear();
    m_forkPrevX = -1.0e30f;
    m_forkForceAt = UINT64_MAX;
    m_forkGatesFor = nullptr;  // a new level may sit where the last one did, with as many objects
    m_forkGatesCount = -1;
    m_forkGates.clear();
    m_forkJumps = 0;
    m_forkDualJumps = 0;
    m_forkWatchX = -1.0e30f;
    m_startMoves = 0;
    m_gpuWarned = false;
    m_live = false;
    m_livePending = false;
    m_ahead = Ahead{};
    m_aheadFailed = false;
    m_aheadWait = AheadWait{};
    m_freeze = Freeze{};
    m_confirmedKillers.clear();
    m_planKiller = 0;
    m_lessons.clear();
    m_planTail.clear();
    m_planTailTick = UINT64_MAX;
    m_planTrace.clear();
    m_lastReplanTick = 0;
    m_planMadeAt = 0;
    m_restorePending = false;
    m_restepping = false;
    m_wouldDie = false;
    m_expectReset = false;
    m_completed = false;
    m_deathKept = UINT64_MAX;
    m_liveGuardLines = 0;
    m_lockedDeathLines = 0;
    m_endSeen = false;
    m_starts.clear();
    forgetRunMemo();
    m_probe = Probe{};
    m_goTo = UINT64_MAX;
    bot->trajectory().useStart(nullptr);
    bot->trajectory().clearPhantoms();
    m_deadEndAt = 0;
    m_deadEndReal = false;
    m_deadEndUnseen = false;  // it belongs to the dead end it was set for, not to the next run
    m_deadEndX = 0.0f;

    m_stats.startTick = tick;
    m_stats.currentTick = tick;
    m_stats.bestTick = tick;
    m_worldDriftBase = world::drifts();
    m_stats.bestX = playerX();
    m_startedAt = std::chrono::steady_clock::now();
    m_lastRateAt = m_startedAt;
    m_lastRateTicks = 0;
    m_stuckBest = tick;
    m_stuckClock = m_startedAt;
    restartStuckCount();
    m_forkBest = 0;
    m_orbBackup = false;  // GucciBot (orbs lane): a run begins without the backup plan
    m_orbBackupTick = 0;
    m_stats.message = "Searching";

    absense::gpu::Client::get().setEnabled(SLSettings::get()->pathfinder.gpu);
    // On the press that starts the search, not inside the first decision: the
    // same program, the same greeting, the same answers - only the third of a
    // second it costs moves out of a slice.
    absense::gpu::Client::get().prewarm();
    // GucciBot (2026-10-23): the Remember solutions switch (off by default),
    // taken now and kept for the run: off, the level's learned solutions are
    // neither read nor written, so a run is cold (they carried hundreds of
    // remembered solutions into runs counted as cold).
    SLSettings::get()->pathfinder.learn = absense::rememberSolutions();
    if (SLSettings::get()->pathfinder.learn) absense::memory::Store::get().open(pl);
    // GucciBot (2026-10-23): the Pathfinder page's "exact start flags" switch
    // (on by default since 2026-11-01), taken now - before the first kept
    // start - and kept for the whole run (PathfinderSettings::exactStartFlags).
    SLSettings::get()->pathfinder.exactStartFlags = absense::exactStartFlags();
    m_clicks = gucci::clicks::savedRules(bot->updater().getTps());
    bot->trajectory().resetExactFlagStats();
    keepAnchor();
    keepStart();
    m_phase = Phase::Deciding;
    m_runningFlag = true;

    log("started at tick %llu, x %.1f of %.1f, tps %.0f, lookahead %.2fs, effort %d%s%s",
        (unsigned long long)tick, playerX(), levelLength(), updater.getTps(),
        kLookahead, SLSettings::get()->pathfinder.effort,
        Bot::get()->trajectory().simulatesBoth(PlayLayer::get(), true) ? ", dual: both players simulated" : "",
        (pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode) ? ", two-player: each player decided in turn" : "");
    log("remember solutions: %s",
        SLSettings::get()->pathfinder.learn
            ? "on (solutions from earlier runs of this level are tried, and new ones saved)"
            : "off (a cold run: nothing from earlier runs of this level is used)");
    log("exact start flags: %s",
        SLSettings::get()->pathfinder.exactStartFlags
            ? "on (a run from a kept start sees each portal, orb, pad and trigger used or not as the game had it at "
              "that tick)"
            : "off (a run from a kept start takes whatever is marked used ahead of its player, and not under it, as "
              "unused)");
    return true;
}

void AbsensePathfinder::stop(const std::string& reason, bool leavingLevel) {
    if (m_phase == Phase::Idle) return;
    auto* bot = Bot::get();
    auto& updater = bot->updater();
    auto& pf = bot->practiceFix();
    // Stopped while the game waited for a decision: that wait is over too
    // (logged before the decision below is let go of, and in the run's total).
    endFreeze("a decision when the run stopped");

    // GucciBot (2026-11-17, pffix lane): the end reached on a path that went
    // through a death the game was kept from dealing is not a solution: its
    // macro dies there when played. Said plainly (short: the queue's note
    // keeps 157 characters of it, the clicks-a-second part included), and it
    // is not saved as a solution; a queue still keeps it as its "furthest".
    const bool throughDeath = m_completed && m_deathKept != UINT64_MAX;
    const bool done = m_completed && !throughDeath;
    // Finished is 100%: where the player is by then is GD's end animation, which
    // moves in real time ("best 98.9%" on a completed level, 2026-12-25).
    if (done) m_stats.bestProgress = 1.0f;
    std::string why = reason;
    if (throughDeath) {
        why = fmt::format("reached the end through a death at tick {} it never went back before: not a solution",
                          m_deathKept);
    }
    if (currentTick() >= m_stats.bestTick) rememberBest();
    m_live = false;
    m_livePending = false;
    m_ahead = Ahead{};
    m_lessons.clear();  // unconfirmed: not learned
    m_phase = Phase::Idle;
    m_runningFlag = false;
    m_restorePending = false;
    m_restepping = false;
    m_expectReset = false;
    m_plan.clear();
    m_plan2.clear();
    m_planIndex = 0;
    m_pairSecondPass = false;
    if (m_decision.searching && !leavingLevel && bot->trajectory().searching()) {
        std::vector<TickInput> dropped;
        (void)bot->trajectory().finishSearch(dropped);  // puts the game state back
    }
    if (m_decision.routeLeg && !leavingLevel) {
        if (auto* traj = bot->trajectory().unsafeInner(); traj && traj->legActive()) (void)traj->finishLeg();
    }
    m_decision = Decision{};
    if (!leavingLevel || PlayLayer::get()) bot->trajectory().useStart(nullptr);  // puts the objects' flags back
    m_probe = Probe{};
    m_goTo = UINT64_MAX;
    m_starts.clear();
    forgetRunMemo();
    if (!leavingLevel || PlayLayer::get()) bot->trajectory().clearPhantoms();

    if (PlayLayer::get()) {
        updater.m_backwardsStepping = m_savedBackstep;
        (void)0;  /* notifyChange: GucciBot's fields are plain */
        if (updater.m_lockDelta != m_savedLockDelta) {
            updater.m_lockDelta = m_savedLockDelta;
            (void)0;  /* notifyChange: GucciBot's fields are plain */
        }
        pf.m_storeEvery = std::max<uint32_t>(1u, m_savedStoreEvery);
        if (Bot::get()->updater().m_maxBackstepFrames != m_savedStoredFrames) {
            Bot::get()->updater().m_maxBackstepFrames = m_savedStoredFrames;
            (void)0;  /* notifyChange: GucciBot's fields are plain */
        }
        // The game goes back to however it was before the search started.
        // It used to stay frozen wherever the search gave up, which looks
        // exactly like the game hanging.
        updater.setPaused(m_savedPaused);
        // And back to the mode it was in (GucciBot). Absense leaves the game
        // recording; here the game carries on after a stop, and the first death
        // while recording wipes everything after the respawn -- the path the
        // search found with it. Switching mode leaves the recording itself alone.
        {
            auto* gb = gucci::GucciEngine::get();
            auto const mode = static_cast<gucci::GucciEngine::Mode>(m_savedMode);
            if (gb->mode != mode) gb->setMode(mode);
            // GucciBot (2026-12-29): stopped in the middle of a recording, the
            // player goes on from here. The button the search still held comes up:
            // held on, it kept the cube jumping, and the player's own next press
            // went into the recording as a second one.
            if (mode == gucci::GucciEngine::Mode::Recording && !m_completed && !leavingLevel) {
                auto* pl = PlayLayer::get();
                pl->m_queuedButtons.clear();
                for (bool const player2 : {false, true}) {
                    if (playerHeld(player2) && (!player2 || separateNow()))
                        pl->queueButton(1, false, bot->replaySystem().sideFor(pl, player2), 0.0);
                }
            }
        }
    }
    releaseAnchors();

    m_stats.seconds = secondsSince(m_startedAt);
    m_stats.message = why;
    // Clicks a second on the path played (step 5), on the page too: whether the
    // run clicks like a person is something to see without opening the log.
    const ClickRate cps = clickRate(m_history, updater.getTps());
    const double cpsAverage = cps.seconds > 0.0 ? (double)cps.clicks / cps.seconds : 0.0;
    if (cps.seconds > 0.0)
        m_stats.message += fmt::format(" ({:.1f} clicks a second on average, {} in the busiest second)", cpsAverage,
                                       cps.busiest);
    // The program stays for the next run (it ends with the game, or when the
    // setting goes off): killing it here made the first decision of every run
    // pay for launching it - a third of a second inside one slice.
    absense::gpu::Client::get().forgetLevel();
    absense::memory::Store::get().close(m_stats.bestProgress);
    // The stop line also says how often the game had to wait for a decision,
    // and for how long in all (realtime; each wait has its own line, endFreeze).
    log("stopped: %s (%llu ticks committed, %llu decisions, %llu simulations, %llu backtracks, best tick %llu, %.1fs; "
        "the game froze %llu times waiting for a decision, %.1f s in all; "
        "%d clicks in %.1f s of play: %.1f a second on average, %d in the busiest second, from tick %d)",
        why.c_str(), (unsigned long long)m_stats.committedTicks, (unsigned long long)m_stats.decisions,
        (unsigned long long)m_stats.simulations, (unsigned long long)m_stats.backtracks,
        (unsigned long long)m_stats.bestTick, m_stats.seconds, (unsigned long long)m_stats.freezes,
        m_stats.freezeSeconds, cps.clicks, cps.seconds, cpsAverage, cps.busiest, cps.busiestFrom);
    if (m_stats.holdAll > 0 || m_stats.holdRuns > 0) {
        log("trim's hold pass: every run held at once %llu times; %llu runs tried one by one - %llu held as they were, "
            "%llu with presses put back (%llu in all), %llu given up at 8 put back, %llu with nothing in the run to explain it",
            (unsigned long long)m_stats.holdAll, (unsigned long long)m_stats.holdRuns,
            (unsigned long long)m_stats.holdAsIs, (unsigned long long)m_stats.holdRefined,
            (unsigned long long)m_stats.holdPutBack, (unsigned long long)m_stats.holdCapped,
            (unsigned long long)m_stats.holdUnexplained);
    }
    if (m_stats.spamThinned > 0 || m_stats.spamFailed > 0) {
        log("trim's spam pass: %llu scripts thinned to the presses their path used (%llu presses out), %llu that did not "
            "hold up thinned",
            (unsigned long long)m_stats.spamThinned, (unsigned long long)m_stats.spamDropped,
            (unsigned long long)m_stats.spamFailed);
    }
    // How fast the simulator really is (AI_PATHFINDER_PLAN.md, R0): every
    // time and memory estimate in the plan waits on these numbers.
    log("speed: %llu simulated ticks in %.1fs of deciding (%.0f ticks/s), %.1f ticks per simulation, "
        "%.1fs going back, %.1fs stepping the real game, one search unit %.3f ms",
        (unsigned long long)m_stats.simulatedTicks, m_stats.secondsSim,
        m_stats.secondsSim > 0.0 ? (double)m_stats.simulatedTicks / m_stats.secondsSim : 0.0,
        m_stats.simulations > 0 ? (double)m_stats.simulatedTicks / (double)m_stats.simulations : 0.0,
        m_stats.secondsRestore, m_stats.secondsReal, m_stats.unitMs);
    {
        // GucciBot (2026-10-23): what keeping the World's caches up cost the
        // run (world::Upkeep): count, seconds, and what each went through.
        const world::Upkeep& u = world::g_upkeep;
        auto part = [](const char* name, const world::Upkeep::Part& p, const char* what) {
            if (p.n == 0) return std::string();
            std::string s = fmt::format("; {} {} in {:.2f}s", p.n, name, p.us / 1e6);
            if (what && p.items > 0) s += fmt::format(" ({:.0f} {} each)", (double)p.items / (double)p.n, what);
            return s;
        };
        std::string line = fmt::format("World upkeep: {} runs set up in {:.2f}s and {} put away in {:.2f}s",
                                       u.runBegins.n, u.runBegins.us / 1e6, u.runEnds.n, u.runEnds.us / 1e6);
        line += part("level reads", u.levelReads, "objects");
        line += part("object writer views", u.materialDefs, nullptr);
        line += part("object tables", u.tables, "objects");
        line += part("live diffs", u.diffs, "moved");
        line += part("carry lists", u.carries, "movers");
        line += part("captures", u.captures, nullptr);
        line += part("start tables", u.startObjects, nullptr);
        line += part("starts stepped", u.stepStarts, "ticks");
        line += part("pending passes", u.pending, "objects");
        line += part("pending column writes", u.pendingColumns, "objects");
        line += part("pending cell writes", u.pendingCells, "objects");
        line += part("pending re-looks after a restore", u.pendingRelooks, "objects");
        // GucciBot (2026-11-01, H1(b)): the pending write-back's check, when a
        // test turned it on (pf_pending_verify), and its first misses.
        const world::PendingCheck& check = world::g_pendingCheck;
        if (world::g_pendingVerify || check.looks > 0)
            line += fmt::format("; pending check {} looked at, {} missed", check.looks, check.missed);
        devlog::log(devlog::Cat::AbsensePathfinder, line);  // (log() stops at 511 characters)
        for (const std::string& note : check.notes)
            devlog::log(devlog::Cat::AbsensePathfinder, "pending check: missed " + note);
    }
    if (m_stats.routeLegs > 0 || m_stats.routeErrors > 0) {
        const double legs = (double)std::max<uint64_t>(1, m_stats.routeLegs);
        log("route: %llu searches to the next gate (%llu found a way, %llu none, %llu out of room or time, %llu could not run, %llu of those stopped by the clock), %.0f ms and %.0f ticks a search on average, %llu route ideas played; %llu dead ends went back to where the route was left, %llu took it there",
            (unsigned long long)m_stats.routeLegs, (unsigned long long)m_stats.routeFound,
            (unsigned long long)m_stats.routeNone, (unsigned long long)m_stats.routeBudget,
            (unsigned long long)m_stats.routeErrors, (unsigned long long)m_stats.legSafety, m_stats.routeMs / legs,
            (double)m_stats.routeTicks / legs, (unsigned long long)m_stats.routeWins,
            (unsigned long long)m_stats.routeJumps, (unsigned long long)m_stats.routeRetaken);
    }
    if (m_stats.probeReal > 0) {
        log("%llu walk-back stops gone back to for real: their kept start could not place its moving objects and "
            "every idea died at once on one it wasn't sure of",
            (unsigned long long)m_stats.probeReal);
    }
    if (m_stats.forkJumps > 0) {
        log("%llu dead ends went back to a portal the path passed untaken, %llu found a way into it there",
            (unsigned long long)m_stats.forkJumps, (unsigned long long)m_stats.forkTaken);
    }
    if (m_orbBackup) {
        // GucciBot (2026-11-19, orbs lane): what the stuck rule's backup plan did.
        log("backup plan (on from tick %llu): %llu ideas touched an orb without clicking it and were run again with "
            "a click there, in %llu extra runs (%llu simulated ticks); %llu ideas kept a click, %llu decisions "
            "played one; %llu decisions ran out of extra runs",
            (unsigned long long)m_orbBackupTick, (unsigned long long)m_stats.orbIdeas,
            (unsigned long long)m_stats.orbRuns, (unsigned long long)m_stats.orbTicks,
            (unsigned long long)m_stats.orbKept, (unsigned long long)m_stats.orbPlayed,
            (unsigned long long)m_stats.orbCapped);
    }
    if (m_stats.driveDecisions > 0 || m_stats.driveHandoffs > 0) {
        log("route drives: %llu decisions played as a leg to the next gate's option, %llu decided by today's engine "
            "(%llu of those with no gate to aim at)",
            (unsigned long long)m_stats.driveDecisions, (unsigned long long)m_stats.driveHandoffs,
            (unsigned long long)m_stats.driveNoGate);
    }
    log("anticheat spike: handed to GD after %llu rewinds (of %llu times back); met %llu times in a collision pass, "
        "ending %llu real passes early",
        (unsigned long long)m_stats.spikeSettles, (unsigned long long)m_stats.backtracks,
        (unsigned long long)m_stats.spikeMet, (unsigned long long)m_stats.spikePasses);
    if (SLSettings::get()->pathfinder.exactStartFlags) {
        // GucciBot (2026-10-23): what exact start flags did:
        // the counts, the lines logged of each kind against its budget (a kind
        // whose lines ran out has more than its lines show), and the last few
        // objects of each kind, logged or not (devlog: log() stops at 511
        // characters).
        const auto x = bot->trajectory().exactFlagStats();
        using T = Trajectory;
        devlog::log(devlog::Cat::AbsensePathfinder,
                    fmt::format("exact start flags: {} kept starts put in use ({} at or ahead of the game, left as it "
                                "has them; {} with no record, left to the old rule); objects that came out other than "
                                "the old rule would have left them: {} portals, pads and orbs kept used ({} lines "
                                "logged, of {}), {} made used again ({}, of {}), {} triggers and others kept used ({}, "
                                "of {}), {} made fresh ({}, of {}); objects written: {} cleared, {} set used again",
                                x.starts, x.ahead, x.unrecorded, x.differ[T::KeptUsed], x.lines[T::KeptUsed],
                                T::kExactLines[T::KeptUsed], x.differ[T::MadeUsed], x.lines[T::MadeUsed],
                                T::kExactLines[T::MadeUsed], x.differ[T::KeptUsedOther], x.lines[T::KeptUsedOther],
                                T::kExactLines[T::KeptUsedOther], x.differ[T::MadeFresh], x.lines[T::MadeFresh],
                                T::kExactLines[T::MadeFresh], x.cleared, x.setAgain));
        const std::string recent = bot->trajectory().exactFlagRecent();
        if (!recent.empty())
            devlog::log(devlog::Cat::AbsensePathfinder, "exact start flags, the last few of each kind: " + recent);
        bot->trajectory().resetExactFlagStats();  // and the log of the objects' flags goes: the run's starts are gone
    }

    if (done) {
        m_phase = Phase::Done;
        if (SLSettings::get()->pathfinder.saveWhenDone) saveResult();
    } else if (!leavingLevel && PlayLayer::get() && m_stats.bestTick > m_stats.startTick &&
               m_bestActions.size() > bot->replaySystem().m_actionAtom.length()) {
        // Stopped after going back: the furthest path is not the live replay
        // any more, so it goes to its own file.
        saveFurthest();
    }
}

void AbsensePathfinder::saveFurthest() {
    auto* bot = Bot::get();
    auto& rs = bot->replaySystem();
    std::string name;
    auto path = gucciMacroPath(PlayLayer::get(), " furthest", name);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    // GucciBot (2026-11-17): numbered past a "<name> furthest" already
    // there, as saveResult numbers wins, so an earlier run's further path
    // (a queue rerun with a shorter limit, say) is never replaced.
    {
        const std::string base = name;
        const std::string ext = gucci::pathToString(path.extension());
        for (int n = 2; std::filesystem::exists(path, ec); ++n) {
            name = fmt::format("{} {}", base, n);
            path = gucci::GucciEngine::get()->getReplayDir() / gucci::pathFromUtf8(name + ext);
        }
    }

    // Swap the furthest actions in, write, swap back.
    std::vector<slc::Action> live = rs.m_actionAtom.m_actions;
    rs.m_actionAtom.m_actions = m_bestActions;
    // GucciBot (2026-11-17): found on this game, so the file says this GD
    // version; the loaded macro keeps its own.
    auto const madeOn = rs.m_madeOnGd;
    auto const madeWith = rs.m_madeWithGb;
    auto const physics = rs.m_physics;
    rs.stampMadeHere();
    rs.save(path);
    rs.m_madeOnGd = madeOn;
    rs.m_madeWithGb = madeWith;
    rs.m_physics = physics;
    rs.m_actionAtom.m_actions = std::move(live);
    m_stats.message += " - furthest path saved as " + name;
    log("furthest path (tick %llu) saved as %s", (unsigned long long)m_stats.bestTick, name.c_str());
}

void AbsensePathfinder::onQuit() {
    if (m_phase == Phase::Finishing) m_completed = true;  // left while the end animation played: found all the same
    if (isRunning()) stop("level closed", true);
    releaseAnchors();
    m_phase = Phase::Idle;
}

void AbsensePathfinder::onForeignReset() {
    // The game has just reset every object's flags itself (and its checkpoint
    // put back the ones before the respawn): whatever a kept start had cleared
    // belongs to the attempt that is over and must not be written back.
    Bot::get()->trajectory().forgetClearedFlags();
    if (!isRunning()) return;
    if (m_expectReset) {
        m_expectReset = false;
        m_restorePending = false;
        m_restepping = false;
        // GucciBot (2026-10-23): a portal the attempt that is over fired, still
        // marked used after going back, would not fire for the real player again
        // while a run from here expects it to (The Nightmare's yellow portal).
        const std::string used = Bot::get()->trajectory().usedAhead(PlayLayer::get(), 4);
        if (!used.empty()) log("back at tick %llu: still marked used ahead: %s", (unsigned long long)currentTick(), used.c_str());
        return;
    }
    stop("the level was reset");
}

void AbsensePathfinder::onLevelComplete() {
    if (!isRunning()) return;
    m_completed = true;
}

bool AbsensePathfinder::onWouldDie(PlayerObject* player, GameObject* object) {
    // Either player dying while the search drives the game is a dead end;
    // the death itself is skipped and the search goes back instead.
    if (!isRunning()) return false;
    // GucciBot (2026-11-18, pfharden lane): a death GD itself would not deal
    // is not a dead end. GD's destroyPlayer returns first while player 1 is
    // locked (read from the game, see settleAnticheatSpike), and GD locks
    // player 1 for its end-of-level animation, which drags the sprite on
    // through whatever is in the way (Calculate's VSC capture "died" 215
    // frames past the end, build -ef). This hook ran before GD's check, so
    // such a hit came to afterTick as a real death, a few hundred ticks
    // before levelComplete sets m_completed: the search backed away from a
    // level it had already beaten. Swallowed as GD would, and not counted.
    // Only where both hold (the end animation has started AND player 1 is
    // locked): a hit with just one of them still counts, the safe side.
    // The player that was hit must be locked too (review, 2026-11-18): if GD
    // checked the hit player's own lock and left player 2 free in a dual, a
    // player-2 hit there would be a real death. Single mode: the hit player
    // is player 1, so nothing changes there.
    if (auto* pl = PlayLayer::get();
        pl && pl->m_levelEndAnimationStarted && pl->m_player1 && pl->m_player1->m_isLocked &&
        (!player || player->m_isLocked)) {
        if (m_lockedDeathLines++ < 10)
            log("tick %llu: player 1 is locked for GD's end animation: a hit GD does not deal, not a death",
                (unsigned long long)currentTick());
        return true;
    }
    const bool firstHit = !m_wouldDie;
    m_wouldDie = true;
    m_wouldDieTick = currentTick();
    if (firstHit) m_wouldDieFirstTick = m_wouldDieTick;
    if (player) m_wouldDieRect = player->getObjectRect(0.3f, 0.3f);
    m_wouldDieP2 = player && PlayLayer::get() && player == PlayLayer::get()->m_player2;
    // Asked here, while the object is still at hand: the death is looked at a
    // tick later (afterTick), by which time the game has moved on.
    m_wouldDieCertainty = world::certaintyOf(GJBaseGameLayer::get(), object);
    // GucciBot (2026-11-12): the killer itself, for the miss line in afterTick
    // (the first hit of the tick).
    if (!firstHit) {
    } else if (object) {
        const cocos2d::CCRect r = object->getObjectRect();
        std::string groups;
        for (int i = 0; i < object->m_groupCount && object->m_groups && i < 10; i++)
            groups += (groups.empty() ? "" : ",") + std::to_string((int)object->m_groups->at(i));
        char buf[512];
        std::snprintf(buf, sizeof buf,
                      "id %d uid %d type %d at (%.1f, %.1f) start (%.1f, %.1f) rot %.1f scale %.2f,%.2f rect "
                      "%.1f,%.1f %.1fx%.1f groups [%s] %s",
                      object->m_objectID, object->m_uniqueID, (int)object->m_objectType, (float)object->m_positionX,
                      (float)object->m_positionY, object->m_startPosition.x, object->m_startPosition.y,
                      object->getRotation(), object->getScaleX(), object->getScaleY(), r.origin.x, r.origin.y,
                      r.size.width, r.size.height, groups.c_str(), world::certaintyName(m_wouldDieCertainty));
        m_wouldDieWhat = buf;
    } else {
        m_wouldDieWhat = "no object (a block's side, the floor or ceiling)";
    }
    return true;
}

// --------------------------------------------------------------- anchors

void AbsensePathfinder::keepAnchor(uint64_t at) {
    auto* bot = Bot::get();
    auto* pl = PlayLayer::get();
    if (!pl) return;
    const uint64_t tick = at == UINT64_MAX ? currentTick() : at;
    if (!m_anchors.empty() && m_anchors.back().tick == tick) return;
    if (m_hasStartAnchor && m_startAnchor.tick == tick) return;

    CheckpointObject* obj = pl->createCheckpoint();
    if (!obj) return;
    obj->retain();
    Anchor a;
    // GucciBot's createCheckpoint takes the frame the state belongs to (Silicate's
    // takes the attempt start and reads the frame itself) -- as in anticroom's port.
    a.state = bot->practiceFix().createCheckpoint(obj, bot->updater().getFrame());
    a.tick = tick;

    // The start state is kept on its own: it is always the last way back.
    if (!m_hasStartAnchor) {
        m_startAnchor = std::move(a);
        m_hasStartAnchor = true;
        return;
    }
    m_anchors.push_back(std::move(a));

    // Every kept state is a full game checkpoint - megabytes on a big level -
    // so there are never many: the recent ones stay dense, the older ones
    // are thinned (going back is local; an old state is the last resort).
    const size_t max = std::clamp<size_t>(SLSettings::get()->pathfinder.maxAnchors, 8, 64);
    while (m_anchors.size() > max) {
        size_t victim = 1;
        uint64_t smallest = UINT64_MAX;
        const size_t half = std::max<size_t>(2, m_anchors.size() / 2);
        for (size_t i = 1; i < half; i++) {
            const uint64_t gap = m_anchors[i + 1].tick - m_anchors[i - 1].tick;
            if (gap < smallest) {
                smallest = gap;
                victim = i;
            }
        }
        if (m_anchors[victim].state.m_checkpoint) m_anchors[victim].state.m_checkpoint->release();
        m_anchors.erase(m_anchors.begin() + (std::ptrdiff_t)victim);
    }
}

size_t AbsensePathfinder::dropOldAnchors(size_t keep) {
    size_t dropped = 0;
    while (m_anchors.size() > keep) {
        if (m_anchors.front().state.m_checkpoint) m_anchors.front().state.m_checkpoint->release();
        m_anchors.pop_front();
        dropped++;
    }
    return dropped;
}

void AbsensePathfinder::dropAnchorsAfter(uint64_t tick) {
    while (!m_anchors.empty() && m_anchors.back().tick > tick) {
        if (m_anchors.back().state.m_checkpoint) m_anchors.back().state.m_checkpoint->release();
        m_anchors.pop_back();
    }
}

void AbsensePathfinder::releaseAnchors() {
    for (auto& a : m_anchors) {
        if (a.state.m_checkpoint) a.state.m_checkpoint->release();
    }
    m_anchors.clear();
    if (m_hasStartAnchor) {
        if (m_startAnchor.state.m_checkpoint) m_startAnchor.state.m_checkpoint->release();
        m_startAnchor = Anchor();
        m_hasStartAnchor = false;
    }
}

// ---------------------------------------------------------------- starts

void AbsensePathfinder::keepStart(uint64_t at) {
    auto* pl = PlayLayer::get();
    if (!pl) return;
    const uint64_t tick = at == UINT64_MAX ? currentTick() : at;
    forgetRunMemo();  // the real game moved on: runs from kept starts may come out differently now
    if (!m_starts.empty() && m_starts.back().tick >= tick) dropStartsAfter(tick > 0 ? tick - 1 : 0);
    Start st;
    st.tick = tick;
    st.sim = Bot::get()->trajectory().captureStart(pl, true);
    if (!st.sim) return;
    m_starts.push_back(std::move(st));
    // As far back as a repair may look, twice over (the limit can be
    // stretched once), plus a little.
    const auto& cfg = SLSettings::get()->pathfinder;
    const double tps = Bot::get()->updater().getTps();
    const size_t keep = (size_t)(kBackSeconds * tps * 2.0 + kLookahead * tps + 64.0);
    while (m_starts.size() > keep) m_starts.pop_front();
}

void AbsensePathfinder::dropStartsAfter(uint64_t tick) {
    forgetRunMemo();  // a dropped start's address can be handed out again
    while (!m_starts.empty() && m_starts.back().tick > tick) m_starts.pop_back();
}

const AbsensePathfinder::Start* AbsensePathfinder::startAt(uint64_t tick) const {
    if (m_starts.empty() || tick < m_starts.front().tick || tick > m_starts.back().tick) return nullptr;
    // One per tick, in order: index by distance from the front.
    const size_t idx = (size_t)(tick - m_starts.front().tick);
    if (idx < m_starts.size() && m_starts[idx].tick == tick) return &m_starts[idx];
    for (const Start& st : m_starts) {
        if (st.tick == tick) return &st;
    }
    return nullptr;
}

// ------------------------------------------------------------- the loop

void AbsensePathfinder::tick() {
    if (!isRunning()) return;
    if (!levelReady()) {
        if (m_completed) {
            noteProgress();
            stop("level complete");
        } else {
            stop("the level is gone");
        }
        return;
    }
    auto* pl = PlayLayer::get();
    if (pl->m_isPaused || absense::modal::isOpen()) {
        m_stuckClock = std::chrono::steady_clock::now();  // waiting for the player is no time on the spot
        m_endAnimSince = m_stuckClock;
        return;  // wait for the player
    }

    // The level is beaten and GD plays its end animation (beginFinish): it calls
    // levelComplete when it's done, in about a second. If another mod keeps it
    // from ending, that never comes: after five seconds the run ends as the
    // finished one it is.
    if (m_phase == Phase::Finishing) {
        if (!m_completed) {
            if (std::chrono::steady_clock::now() - m_endAnimSince <= std::chrono::seconds(5)) return;
            log("tick %llu: GD's end animation hasn't ended after 5 seconds (another mod?): the level counts as beaten",
                (unsigned long long)currentTick());
            m_completed = true;
        }
        noteProgress();
        stop("level complete");
        return;
    }

    // The stuck rule, whatever the route setting: the best tick not moving on
    // for kStuckDecisions decisions in a row (pf_stuck_work, the default) or
    // five minutes of wall clock (the switch off), and the run stops and says
    // where. Wall-clock time between two slices counts up to ten seconds, so a
    // hitch of the whole machine is not taken for minutes of searching.
    // GucciBot (2026-11-17, pf3 lane): the work count replaces 11-15's
    // thinking-plus-played clock (pf2 lane), which still depended on the PC:
    // how much thinking fits in a frozen frame, and the game's own speed. Only
    // when a stuck run ends changes; nothing decided reads any of this.
    {
        const auto now = std::chrono::steady_clock::now();
        const double wall = std::clamp(std::chrono::duration<double>(now - m_stuckClock).count(), 0.0, 10.0);
        const uint64_t decisions = m_stats.decisions;
        // GucciBot (2026-11-16, pf3 lane; pf_fork_dual): after a fork jump the
        // route is a new one, and until it gets past the old furthest tick, its
        // own furthest since the jump is what has to keep moving on. On GRIEF the
        // jump took the hidden cube portal, but the two-player cube part after it
        // waited 5-20 s a decision on a busy PC, and five minutes after the jump
        // the rule stopped a run still moving, 160 ticks past the portal.
        // Ticks at or past the old best don't count; the best moving on ends
        // it. Nor does any tick while a jump back or a restore is under way:
        // until the jump's rewind lands the game still stands at the floor
        // stop it jumped from, past the fork, and counting that tick would
        // leave the new route nothing to beat (review, 11-17).
        const uint64_t nowTick = currentTick();
        const bool settled = m_phase != Phase::Backtracking && m_phase != Phase::Restoring && m_goTo == UINT64_MAX;
        if (m_forkBest != 0 && m_stats.bestTick != m_stuckBest) m_forkBest = 0;
        if (m_forkBest != 0 && settled && nowTick > m_forkBest && nowTick < m_stuckBest) {
            m_forkBest = nowTick;
            restartStuckCount();
        } else if (m_stats.bestTick != m_stuckBest) {
            // How close the stall that just ended came to the rule, for the
            // next time its limit is looked at (kStuckLogDecisions).
            const uint64_t tries = decisions - m_stuckDecisions;
            if (tries >= kStuckLogDecisions)
                log("stuck rule: the furthest moved on from tick %llu to %llu after %llu decisions (the rule stops at "
                    "%llu) and %.0f s",
                    (unsigned long long)m_stuckBest, (unsigned long long)m_stats.bestTick, (unsigned long long)tries,
                    (unsigned long long)kStuckDecisions, m_stuckWallSeconds);
            m_stuckBest = m_stats.bestTick;
            restartStuckCount();
        } else {
            m_stuckWallSeconds += wall;
        }
        m_stuckClock = now;
        const uint64_t tries = decisions - m_stuckDecisions;
        std::string why;
        bool backstop = false;  // GucciBot (orbs lane): the 60-minute rule fired
        if (!absense::stuckWork()) {
            if (m_stuckWallSeconds >= kStuckSeconds)
                why = fmt::format("stuck at x {:.0f} (tick {}) for 5 minutes", m_stats.bestX, m_stats.bestTick);
        } else if (tries >= kStuckDecisions) {
            why = fmt::format("stuck at x {:.0f} (tick {}): {} decisions in a row got no further", m_stats.bestX,
                              m_stats.bestTick, tries);
        } else if (m_stuckWallSeconds >= kStuckWallSeconds) {
            why = fmt::format("stuck at x {:.0f} (tick {}) for 60 minutes", m_stats.bestX, m_stats.bestTick);
            backstop = true;
        }
        if (!why.empty()) {
            // GucciBot (2026-11-19, orbs lane): the first time a run gets here,
            // its backup plan begins instead of the stop (engageOrbBackup).
            // Not on the 60-minute backstop: that one is there so nothing runs
            // forever, and it keeps counting through the backup plan. While a
            // restore is under way the plan waits for it to land (the stop and
            // its lines wait with it; the slice goes on as usual meanwhile) -
            // but never past the backstop's 60 minutes, which the rules above
            // do not reach once the work rule has fired: a restore that never
            // lands still ends the run.
            const bool backup = !m_orbBackup && !backstop;
            const bool waits = backup && orbBackupWaits();
            if (!waits || m_stuckWallSeconds >= kStuckWallSeconds) {
                log("%s: the furthest it got has not moved on (%llu decisions, %.0f s)", why.c_str(),
                    (unsigned long long)tries, m_stuckWallSeconds);
                if (backup && !waits) {
                    engageOrbBackup(why);
                    return;
                }
                // The stop says the backup plan was tried; " - furthest path
                // saved as <name>" stays the message's last part (the queue
                // reads the name from there to the end).
                if (m_orbBackup)
                    why += fmt::format(" (after the backup plan too: from tick {} its look-ahead tried clicking the "
                                       "orbs it touches)",
                                       m_orbBackupTick);
                giveUp(why);
                return;
            }
        }
    }

    const auto frameStart = std::chrono::steady_clock::now();
    // How long this slice may take. Two different jobs, so two budgets:
    //  - live: the plan is being played at real speed and this only decides
    //    about where the plan ends. It takes what is left of a frame at the
    //    target rate and never more than half of one, so the game does not
    //    stutter and the real player does not drift off the plan.
    //  - frozen: the game is stopped waiting for a decision, so the slice
    //    takes the whole "time per frame" setting - less what the frame costs
    //    anyway, so the frame lands near the setting instead of on top of it.
    //    The frame is still drawn after every slice, so the page being read
    //    and the stop key keep answering.
    // What the frame costs besides the slice is measured (noteFrameCost)
    // rather than inferred from the gap between slices, and it is always
    // subtracted. There is no branch that hands back the whole cap because
    // the game was slow - that one was backwards, and it was the whole reason
    // realtime sat at ten frames a second: a game costing 58 ms was answered
    // with 100 ms of thinking on top of it instead of 2 ms. And there is no
    // "a little more next time", which used to climb to the cap during quiet
    // play and also rewarded a slice that had just overrun by two seconds.
    {
        const auto& pcfg = SLSettings::get()->pathfinder;
        const double targetFps = std::clamp(Bot::get()->updater().m_fpsTarget, 30.0, 360.0);
        const double frame = 1000.0 / targetFps;
        const double cap = std::clamp(pcfg.frameBudgetMs, kMinBudgetMs, 200.0);
        // The worse of the last frame and the running average, so one spike is
        // paid for at once and one quiet frame does not undo it.
        const double gameMs = std::clamp(std::max(m_gameMs, m_gameMsAvg), 0.0, 500.0);
        if (m_live) {
            m_budgetMs = std::clamp(frame - gameMs, kMinBudgetMs, std::min(cap, frame * kLiveFrameShare));
            // GucciBot (2026-10-23): ... except in the plan's last quarter
            // second while the decision about its end is still being made:
            // then the slice takes what it would with the game frozen, and the
            // game slows down there instead of stopping dead a moment later.
            // The slice's time comes out of the frame's ticks (calculateSteps),
            // so the plan lasts longer while the decision gets most of the
            // clock - most of ToE2's freezes missed the plan's end by a fraction
            // of a second. Nothing decided or played changes, only which
            // frames the work lands in.
            const size_t left = m_plan.size() > m_planIndex ? m_plan.size() - m_planIndex : 0;
            if (m_ahead.active && left <= (size_t)std::lround(Bot::get()->updater().getTps() / 4.0))
                m_budgetMs = std::clamp(cap - gameMs, kMinBudgetMs, cap);
        } else if (!pcfg.smooth) {
            m_budgetMs = cap;  // as fast as it goes, but the frame still gets drawn
        } else {
            m_budgetMs = std::clamp(cap - gameMs, kMinBudgetMs, cap);
            // GucciBot (2026-11-15, pf lane; the test switch pf_frozen_share):
            // the game is frozen waiting for this decision, so the slice gets
            // at least what the game's own frame costs, up to the setting:
            // about half the wall clock while a frame costs no more than the
            // setting, less when it costs more (GRIEF, a 50.6 ms frame against
            // 30 ms slices: about 37%). On by default since the 2026-11-15
            // cold regression; pf_frozen_share false is the old way. Without it a frame costing
            // over 31 ms left 2 ms a frame: GRIEF's decision at tick 11748 took
            // 294 s for 15.8 s of thinking. The frozen screen draws less often
            // (a 40 ms frame: about 14 a second instead of 24); nothing decided
            // changes, only how fast it is reached (the budgets that decide are
            // simulated ticks and fixed card rounds, see kGpuTargetMs).
            if (absense::frozenShare()) m_budgetMs = std::max(m_budgetMs, std::clamp(gameMs, kMinBudgetMs, cap));
            // GucciBot (2026-11-16, pf2 lane; the test switch pf_frozen_long):
            // on a level whose own frames are slow the slice may take up to
            // kFrozenLongShare times the frame's cost, past the setting, up to
            // kFrozenLongMaxMs. GRIEF's frames cost 46-132 ms (457 ms at its
            // heaviest kept-start decision) against 33 ms slices: about 30% of
            // a 40-minute run was the game's own frames while it waited. With
            // four times the frame the search gets about 80% of the wall clock
            // (30% on a 457 ms frame instead of 7%) and the frozen screen still
            // redraws at least four times a second. A level whose frames cost
            // a quarter of the setting or less is unchanged. Nothing decided
            // reads the clock (see pf_frozen_share above), so only how fast a
            // decision is reached changes.
            if (absense::frozenLong())
                m_budgetMs = std::max(m_budgetMs, std::clamp(gameMs * kFrozenLongShare, kMinBudgetMs, kFrozenLongMaxMs));
        }
    }
    const double budget = m_budgetMs / 1000.0;
    m_forcedThisSlice = false;  // one forced unit per slice, not one per loop
    m_unitTimed = false;        // nothing of the last slice is still being timed
    m_stats.budgetMs = m_budgetMs;
    if (m_decision.active) {
        // GucciBot (2026-11-15, pf lane): for a slow decision's log line.
        m_decision.frames++;
        m_decision.gameMsSum += std::max(m_gameMs, m_gameMsAvg);
        m_decision.budgetMsSum += m_budgetMs;
    }
    m_deadline = frameStart + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(budget));

    while (isRunning() && secondsSince(frameStart) < budget) {
        // The player's numbers broke (core/runaway.hpp): no more ticks on it,
        // the next frame stops the search.
        if (gucci::runaway::pending()) goto done;
        // GucciBot (2026-12-27): the level is beaten; see beginFinish. Not by a
        // path that died: one going back, one with a death it hasn't gone back
        // before yet (it may be probing for where to), or one whose last frame
        // ran on past the plan's end into a death (the phase below looks at
        // that first).
        bool const died = m_phase == Phase::Backtracking || m_phase == Phase::Restoring ||
                          m_deathKept != UINT64_MAX || (!m_live && m_wouldDie);
        if (!died && endAnimationHasPlayer()) {
            beginFinish();
            if (m_phase == Phase::Finishing) goto done;
        }
        switch (m_phase) {
            case Phase::Restoring:
                if (m_restorePending) {
                    // The restore runs in the frozen tick after this frame.
                    goto done;
                }
                finishRestore();
                break;
            case Phase::Deciding:
                if (!m_live && m_pauseAt != UINT64_MAX) {
                    // Stopped in realtime a few ticks late (the frame's ticks
                    // ran on): back to where it was meant to stop.
                    const uint64_t at = m_pauseAt;
                    m_pauseAt = UINT64_MAX;
                    if (currentTick() > at) {
                        if (rewindTo(at)) goto done;
                        noteRunOnDeath(at);
                    }
                }
                if (m_ahead.active && !m_live && currentTick() > m_ahead.tick) {
                    // The plan ran out mid-frame and the game ran on a tick
                    // or two past where the decision is about: back there
                    // first, so the plan it makes starts where it should.
                    if (rewindTo(m_ahead.tick)) goto done;  // the restore runs in the frozen tick
                    noteRunOnDeath(m_ahead.tick);
                    cancelAhead();  // no stored frame to go back to: decide from where it is
                }
                decide();
                break;
            case Phase::Probing:
                probe();
                break;
            case Phase::Committing:
                if (m_live) {
                    // The game plays the plan itself; this decides about
                    // where the plan ends meanwhile.
                    if (m_ahead.active) {
                        decide();
                        // GucciBot (2026-11-18, pfharden lane): a dead end
                        // decided ahead is handed over here, at once, as the
                        // Backtracking case below does it. Left to that case,
                        // it waited for another pass of this loop, and when
                        // the decision used up the slice there was none: the
                        // game ran the next frame live with the phase at
                        // Backtracking, where liveInput plays nothing and
                        // keeps no books (a death in those ticks was never
                        // recorded, and the history drifted from what the
                        // game played).
                        if (m_phase == Phase::Backtracking && m_ahead.active) {
                            cancelAhead();
                            m_aheadFailed = true;
                            m_phase = Phase::Committing;
                        }
                    } else if (m_planIndex < m_plan.size()) {
                        beginAhead();
                        if (!m_ahead.active) goto done;  // nothing to decide ahead of: wait for the plan
                    } else {
                        pauseLive();
                        // GucciBot (2026-10-23): the plan ran out between two
                        // frames with nothing decided about its end: the game
                        // waits for that decision just as when the plan runs
                        // out in liveInput, so it is a freeze too (it was not
                        // counted). Not when the last tick's bookkeeping, run
                        // by pauseLive, has just found a death or a drift.
                        // GucciBot (2026-11-17, pffix lane): nor is the phase
                        // that bookkeeping set overwritten. A death on the
                        // plan's last tick (a plan played into the death "to
                        // see what the game says" ends exactly there) set
                        // Backtracking, and this put Deciding over it: the
                        // search decided on from the tick after a death the
                        // game had been kept from dealing, and the saved macro
                        // died there when played (Dry Out, 49.65%, a "100%
                        // level complete" run).
                        if (m_phase == Phase::Committing) {
                            if (!m_completed) beginFreeze();
                            m_phase = Phase::Deciding;
                        }
                    }
                    break;
                }
                if (!commitTick()) goto done;
                break;
            case Phase::Backtracking:
                if (m_ahead.active) {
                    // A dead end seen from where the plan ends, not from
                    // where the game is: the plan (verified that far) plays
                    // out, and the decision at its end, from the real state,
                    // sees the same dead end with the right bookkeeping.
                    cancelAhead();
                    m_aheadFailed = true;
                    m_phase = Phase::Committing;
                    break;
                }
                pauseLive();
                // A freeze whose decision found a dead end ends here: going
                // back is the repair's time, not a wait for a decision.
                endFreeze("a decision that found a dead end, going back");
                beginBacktrack();
                goto done;
            default:
                goto done;
        }
        if (m_completed) {
            noteProgress();
            stop("level complete");
            goto done;
        }
    }
done:
    // GucciBot (2026-11-18, pfharden lane): the game never runs live past a
    // slice with the phase other than Committing: liveInput would skip every
    // tick of the next frame (no input, no bookkeeping). Stopped here
    // instead, its last tick's bookkeeping done; the phase's own case carries
    // on from where the game is next frame.
    if (m_live && m_phase != Phase::Committing) {
        static const char* const kPhase[] = {"idle", "deciding", "committing", "going back",
                                             "probing", "restoring", "finishing", "done"};
        if (m_liveGuardLines++ < 20)
            log("tick %llu: the game was left live with the search %s; stopped it until that is done",
                (unsigned long long)currentTick(), kPhase[(int)m_phase]);
        pauseLive();
    }
    m_lastSliceStart = frameStart;
    m_lastSliceMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frameStart).count();
    m_stats.sliceMs = m_lastSliceMs;
    m_stats.currentTick = currentTick();
    m_stats.seconds = secondsSince(m_startedAt);
    m_stats.worldDrift = world::drifts() - m_worldDriftBase;
    const float len = levelLength();
    m_stats.progress = len > 0.0f ? std::clamp(playerX() / len, 0.0f, 1.0f) : 0.0f;
    const double sinceRate = secondsSince(m_lastRateAt);
    if (sinceRate >= 1.0) {
        m_stats.ticksPerSecond = (double)(m_stats.committedTicks - m_lastRateTicks) / sinceRate;
        m_lastRateTicks = m_stats.committedTicks;
        m_lastRateAt = std::chrono::steady_clock::now();
    }
    // The memory is written in a frame the search already owns, never in the
    // middle of a live physics tick (see Store::remember).
    if (!m_live) absense::memory::Store::get().saveIfDue();
}

// One unit of work is indivisible: a whole run of one idea over the look, a
// whole try of the trim, a whole robustness check. At a high tick rate, or
// with the look widened by a repair, one of those is tens of milliseconds -
// more than a whole slice is allowed. Each of those loops used to force one
// unit of its own ("or nothing would ever get done"), and one slice runs
// several of the loops, so a slice allowed eight milliseconds ran five units
// and took a hundred. Only the first unit of the whole slice is forced now;
// the rest wait for the next frame. The same units run, on the same ideas, in
// the same order - only which frame each one lands in changes, and the game
// is either frozen or playing a plan that was verified before any of this.
bool AbsensePathfinder::mayWork() {
    const auto at = std::chrono::steady_clock::now();
    // The unit that was allowed through last time has just finished: this is
    // where it gets measured. What one costs is not knowable in advance (it
    // depends on the tick rate, on how wide a repair has opened the look, and
    // on how often a steer re-asks) so it is learned from the ones that run.
    if (m_unitTimed) {
        m_unitTimed = false;
        const double cost = std::chrono::duration<double, std::milli>(at - m_unitStart).count();
        if (cost > 0.0 && cost < 1000.0) {
            // Believed quickly when a piece turns out cheap, slowly when one
            // turns out dear. The stages are not alike - judging one of the
            // hundreds of cheap ideas is a fraction of a millisecond, a steer
            // over a widened look is tens - and an estimate left high by the
            // dear stage would let only one cheap idea through a frame.
            m_unitMs = m_unitMs <= 0.0             ? cost
                       : cost < m_unitMs           ? m_unitMs * 0.4 + cost * 0.6
                                                   : m_unitMs * 0.75 + cost * 0.25;
            m_stats.unitMs = m_unitMs;
        }
    }
    auto go = [&] {
        m_unitStart = at;
        m_unitTimed = true;
        m_forcedThisSlice = true;
        return true;
    };
    if (at < m_deadline) {
        // A unit cannot be stopped once it has started, so starting one that
        // will not fit is how a slice allowed eight milliseconds ends up
        // taking fifty. One only starts if what is left of the slice can hold
        // most of one - unless the slice has not managed a single unit yet,
        // in which case it starts anyway and the slice runs long, because a
        // slice that does nothing would never get anywhere.
        const double left = std::chrono::duration<double, std::milli>(m_deadline - at).count();
        if (!m_forcedThisSlice || m_unitMs <= 0.0 || left >= m_unitMs * 0.6) return go();
        return false;
    }
    if (m_forcedThisSlice) return false;
    return go();
}

AbsensePathfinder::ViewInfo AbsensePathfinder::viewInfo() const {
    ViewInfo v;
    const Decision& d = m_decision;
    v.waiting = isRunning() && !m_live && d.active && (m_phase == Phase::Deciding || m_phase == Phase::Probing);
    if (!v.waiting) return v;
    v.repairing = m_repair.active || m_probe.active;
    v.key = (uint64_t)d.began.time_since_epoch().count();
    v.horizon = d.H;
    v.judged = d.tried.size();
    if (d.best >= 0 && (size_t)d.best < d.candidates.size()) {
        const Candidate& b = d.candidates[(size_t)d.best];
        v.best = d.best;
        v.bestSurvived = b.survived;
        v.bestComplete = b.complete;
        if (d.bestTraceFor == d.best && !d.bestTrace.empty()) v.bestTrace = &d.bestTrace;
    }
    return v;
}

void AbsensePathfinder::noteFrameCost(double gameMs, double restoreMs) {
    // What the frame cost besides the slice itself. The restore is the
    // search's own work but it lands outside the slice (the frozen tick runs
    // after tick() returns), so it is counted here: the next slice is cut by
    // it, instead of being charged to "the game" and misread as the game
    // being slow.
    const double cost = std::clamp(gameMs + restoreMs, 0.0, 500.0);
    m_gameMs = cost;
    m_gameMsAvg = m_gameMsAvg <= 0.0 ? cost : m_gameMsAvg * 0.8 + cost * 0.2;
    m_stats.gameMs = cost;
}

// The stuck rule's counts start over (see tick()): the best tick moved on,
// a fork jump, or the new route after one moved on.
void AbsensePathfinder::restartStuckCount() {
    m_stuckDecisions = m_stats.decisions;
    m_stuckWallSeconds = 0.0;
}

void AbsensePathfinder::noteProgress() {
    const uint64_t tick = currentTick();
    if (tick > m_stats.bestTick) {
        m_stats.bestTick = tick;
        m_stats.bestX = playerX();
        const float len = levelLength();
        m_stats.bestProgress = len > 0.0f ? std::clamp(playerX() / len, 0.0f, 1.0f) : 0.0f;
    }
}

void AbsensePathfinder::rememberBest() {
    m_bestActions = Bot::get()->replaySystem().m_actionAtom.m_actions;
}

// --------------------------------------------------------------- search

// How far into the level a run ended, in whole blocks. Whole blocks, not
// units, so that two runs that end in the same place have the same key
// whatever the last tick's fraction: the trim then only separates them when
// something really did carry one of them further - a speed portal, a
// teleport portal. 0 whenever "further" means nothing: a platformer level
// (the player can walk back the way it came) and a reversed section (the
// player travels towards smaller x, so the run that gets further has the
// smaller x and would look like a step back).
static int reachOf(float x, bool goingLeft) {
    auto* pl = PlayLayer::get();
    if (!pl || pl->m_isPlatformer) return 0;
    if (goingLeft) return 0;  // the run's own end state, not the live player's
    return (int)std::floor(x / 30.0f);
}

// Events are presses plus state changes without a press (a release, or a
// hold that starts without a fresh push), counted from the real state.
void AbsensePathfinder::countEvents(Candidate& c, bool held, int window) {
    c.events = 0;
    c.eventsWindow = 0;
    c.firstEvent = -1;
    for (size_t i = 0; i < c.inputs.size(); i++) {
        const bool prevHeld = i == 0 ? held : c.inputs[i - 1].held;
        const int ev = c.inputs[i].presses + ((c.inputs[i].held != prevHeld && c.inputs[i].presses == 0) ? 1 : 0);
        if (ev > 0 && c.firstEvent < 0) c.firstEvent = (int)i;
        c.events += ev;
        if ((int)i < window) c.eventsWindow += ev;
    }
}

void AbsensePathfinder::addCandidate(std::vector<Candidate>& out, std::vector<TickInput> inputs, std::string name, bool held) {
    Candidate c;
    c.name = std::move(name);
    c.inputs = std::move(inputs);
    countEvents(c, held, m_decision.window);
    out.push_back(std::move(c));
}

// Is there an orb the game re-fires on every new press (physics/player.cpp:206)
// within reach of this decision? Only a ring can be spammed - m_isMultiActivate
// is set on pads and other enhanced objects too (physics/object.cpp:6) - and only
// one this decision can actually get to is worth hundreds of spam ideas.
static bool multiActivateRingNear(GJBaseGameLayer* pl, float fromX, float toX) {
    static GJBaseGameLayer* forLayer = nullptr;
    static int forCount = -1;
    static std::vector<float> xs;  // sorted; the object list does not change while played
    const int n = pl && pl->m_objects ? pl->m_objects->count() : 0;
    if (pl != forLayer || n != forCount) {
        forLayer = pl;
        forCount = n;
        xs.clear();
        for (int i = 0; i < n; i++) {
            auto* o = static_cast<GameObject*>(pl->m_objects->objectAtIndex(i));
            switch (o->m_objectType) {  // the kinds the collision pass treats as rings (physics/collisions.cpp:530-540)
                case GameObjectType::CustomRing:
                case GameObjectType::DashRing:
                case GameObjectType::DropRing:
                case GameObjectType::GravityDashRing:
                case GameObjectType::GravityRing:
                case GameObjectType::GreenRing:
                case GameObjectType::PinkJumpRing:
                case GameObjectType::RedJumpRing:
                case GameObjectType::SpiderOrb:
                case GameObjectType::YellowJumpRing:
                case GameObjectType::TeleportOrb: break;
                default: continue;
            }
            auto* e = geode::cast::typeinfo_cast<EnhancedGameObject*>(o);
            if (e && e->m_isMultiActivate) xs.push_back((float)o->m_positionX);
        }
        std::sort(xs.begin(), xs.end());
    }
    if (xs.empty() || fromX > toX) return false;
    const auto it = std::lower_bound(xs.begin(), xs.end(), fromX);
    return it != xs.end() && *it <= toX;
}

void AbsensePathfinder::buildCandidates(std::vector<Candidate>& out, bool held, int horizon) {
    const auto& cfg = SLSettings::get()->pathfinder;
    const double tps = Bot::get()->updater().getTps();
    const double scale = std::max(1.0, tps / 240.0);
    const int H = horizon;

    auto tick = [&](double base) { return std::clamp<int>((int)std::lround(base * scale), 0, H - 1); };

    // Where the first change of input can happen.
    std::vector<int> offsets;
    {
        static constexpr int kBase[] = {0, 1, 2, 3, 4, 6, 8, 10, 12, 16, 20, 24, 32, 40, 48, 64, 80, 96, 128, 160, 192, 240};
        int idx = 0;
        for (int b : kBase) {
            if (cfg.effort <= 0 && (idx++ % 2) == 1) continue;
            const int k = tick(b);
            if (k >= H) break;
            if (offsets.empty() || offsets.back() != k) offsets.push_back(k);
        }
        if (cfg.effort >= 2) {
            // Every tick for the first 24 at 240 TPS; at higher tick rates
            // the same moments, not every one of the many more ticks.
            const int fine = std::min(H - 1, tick(24));
            const int stride = std::max(1, (int)std::lround(scale));
            for (int k = 0; k <= fine; k += stride) {
                if (std::find(offsets.begin(), offsets.end(), k) == offsets.end()) offsets.push_back(k);
            }
            std::sort(offsets.begin(), offsets.end());
        }
    }

    auto base = [&]() { return std::vector<TickInput>((size_t)H, TickInput{0, held}); };
    char name[64];

    // Nothing changes.
    addCandidate(out, base(), "keep", held);

    // Holds of one and two ticks (a press let go on the next tick, or the
    // one after) up to long ones; the same lengths let go and pressed again
    // when already holding.
    // The lengths humans hold for: from 1552 human macros (680,760 presses),
    // a hold is 11 ticks at the 10th percentile, 25 at the median and 65 at
    // the 90th, at 240 TPS. The short ones are the spam and swift shapes.
    std::vector<int> holdLengths = {1, 2, std::max(3, tick(3)), tick(6), tick(11), tick(25), tick(48), tick(65)};
    holdLengths.erase(std::unique(holdLengths.begin(), holdLengths.end()), holdLengths.end());

    // The fastest speed in the game (bot/updater.cpp:82), so the window can
    // only be too wide - a speed portal inside the horizon must never hide an
    // orb that is in fact reachable - and both ways, for reversed sections.
    const float span = (576.0f / (float)tps) * (float)H + 60.0f;
    // Around where this decision starts (a kept start, or a start carried to
    // the end of the plan being played), not where the live player is now.
    const float fromX = decisionState(m_decision).x;
    const bool multi = cfg.doubleClicks &&
                       multiActivateRingNear(PlayLayer::get(), fromX - span, fromX + span);
    const int screen = screenTicks(H);  // the Rest stage's first look

    for (int k : offsets) {
        if (cfg.holdInputs) {
            // Hold from k on (or let go at k when already holding).
            auto v = base();
            if (!held) {
                v[(size_t)k] = {1, true};
                for (int j = k + 1; j < H; j++) v[(size_t)j] = {0, true};
                std::snprintf(name, sizeof(name), "hold from %d", k);
            } else {
                for (int j = k; j < H; j++) v[(size_t)j] = {0, false};
                std::snprintf(name, sizeof(name), "release at %d", k);
            }
            addCandidate(out, std::move(v), name, held);
        }
        // A tap at k, released after.
        {
            auto v = base();
            v[(size_t)k] = {1, false};
            for (int j = k + 1; j < H; j++) v[(size_t)j] = {0, false};
            std::snprintf(name, sizeof(name), "tap at %d", k);
            addCandidate(out, std::move(v), name, held);
        }
        if (cfg.doubleClicks) {
            auto v = base();
            v[(size_t)k] = {2, false};
            for (int j = k + 1; j < H; j++) v[(size_t)j] = {0, false};
            std::snprintf(name, sizeof(name), "double at %d", k);
            addCandidate(out, std::move(v), name, held);
        }
        // The gate on where a burst may start (the first tick(48) of the
        // horizon) is only there to keep the idea count down. On a level
        // with an orb that fires again on every press the spam is the way
        // past, and the corridor it is needed in can be anywhere in the
        // horizon - at 1000 TPS tick(48) is 200 of 4000 ticks, and the orb
        // at x 207.7 is 660 ticks into a decision made at tick 0.
        if (cfg.doubleClicks && (k <= tick(48) || multi)) {
            // Orb spam: a press, a release and a press inside one tick, let
            // go on the next - the UFO's black orb spam unit - so many times
            // in a row.
            // The unit is two ticks at any tick rate, so the counts are
            // scaled: 16 cycles is 133 ms at 240 TPS but only 32 ms at 1000,
            // and a drop-orb corridor is ridden on seconds of it. The raw
            // counts stay as well, or the cheapest idea at 1000 TPS would be
            // four activations and "touch this orb once" would be gone.
            // Crossing a corridor whose whole width is orb is not a count at
            // all: that is the shape right below, which never stops.
            std::vector<int> spamCycles;
            const int spamUnit = std::max(1, (int)std::lround(scale));
            for (const int c : {1, 2, 4, 8, 16}) {
                spamCycles.push_back(c);
                if (spamUnit > 1) spamCycles.push_back(c * spamUnit);
            }
            std::sort(spamCycles.begin(), spamCycles.end());
            spamCycles.erase(std::unique(spamCycles.begin(), spamCycles.end()), spamCycles.end());
            for (int cycles : spamCycles) {
                if (cycles <= 0 || k + 2 * cycles > H) continue;
                auto v = base();
                for (int j = 0; j < cycles; j++) {
                    v[(size_t)(k + 2 * j)] = {2, true};
                    v[(size_t)(k + 2 * j + 1)] = {0, false};
                }
                for (int j = k + 2 * cycles; j < H; j++) v[(size_t)j] = {0, false};
                std::snprintf(name, sizeof(name), "orb spam x%d at %d", cycles, k);
                addCandidate(out, std::move(v), name, held);
            }
            // ... and one that never stops. A UFO rides a drop-orb corridor on
            // this unit repeated the whole way, which no fixed number of cycles
            // reaches: sixteen of them is 32 ticks, a thirtieth of a second at
            // 1000 TPS, against a horizon of four seconds.
            // Below the screen the sustained block already builds this exact
            // script as "orb spam on/2 at k": one of them, not both.
            if (!multi || k >= screen) {
                auto v = base();
                int j = k;
                for (; j + 1 < H; j += 2) {
                    v[(size_t)j] = {2, true};
                    v[(size_t)(j + 1)] = {0, false};
                }
                for (; j < H; j++) v[(size_t)j] = {0, false};  // an odd last tick: let go, not left held
                std::snprintf(name, sizeof(name), "orb spam at %d", k);
                addCandidate(out, std::move(v), name, held);
            }
        }
        if (cfg.holdInputs) {
            for (int L : holdLengths) {
                if (L <= 0 || k + L >= H) continue;
                auto v = base();
                if (!held) {
                    v[(size_t)k] = {1, true};
                    for (int j = k + 1; j < k + L; j++) v[(size_t)j] = {0, true};
                    for (int j = k + L; j < H; j++) v[(size_t)j] = {0, false};
                    std::snprintf(name, sizeof(name), "hold %d at %d", L, k);
                } else {
                    for (int j = k; j < k + L; j++) v[(size_t)j] = {0, false};
                    v[(size_t)(k + L)] = {1, true};
                    for (int j = k + L + 1; j < H; j++) v[(size_t)j] = {0, true};
                    std::snprintf(name, sizeof(name), "release %d at %d", L, k);
                }
                addCandidate(out, std::move(v), name, held);
            }
        }
    }

    // Sustained orb spam. A corridor ridden on a multi-activate orb (the
    // black orb UFO spam) needs the unit pressed over and over for as long
    // as the corridor lasts - 1170 ticks of it at 1000 TPS on the 390 unit
    // one at x 195..585 - so the shape has to run to the end of the horizon
    // instead of stopping after sixteen cycles (32 ticks, ten units of x).
    //   The cadence is ticks per press. The unit measured on this level is a
    // press every other tick at 1000 TPS, so the raw 2 comes first; the
    // rate-scaled ones follow in case what an orb wants is the fire rate and
    // not the tick (at 240 TPS they collapse back to 2, 3 and 4).
    //   Where it may start: every ordinary offset inside the screen - the
    // first max(96, H/8) ticks every idea is judged over in the Rest stage -
    // at every cadence, because those are the starts the screen can tell
    // apart. An idea whose first press falls past the screen screens exactly
    // as "keep" does (the shortcut in decide()), so beyond it only the
    // measured cadence is offered, one start every tick(48): enough to reach
    // an orb the next decision is not yet within a screen of, without
    // hundreds of indistinguishable ideas crowding the tie for the 32 places
    // the whole horizon is run for.
    if (multi) {
        std::vector<int> cadences;
        for (const double b : {2.0, 2.0 * scale, 3.0 * scale, 4.0 * scale}) {
            const int p = std::max(2, (int)std::lround(b));
            if (std::find(cadences.begin(), cadences.end(), p) == cadences.end()) cadences.push_back(p);
        }
        auto addSpam = [&](const int k, const int period) {
            if (k < 0 || period <= 0 || k + 2 * period >= H) return;
            auto v = base();
            for (int j = k; j < H; j++)
                v[(size_t)j] = ((j - k) % period == 0) ? TickInput{2, true} : TickInput{0, false};
            std::snprintf(name, sizeof(name), "orb spam on/%d at %d", period, k);
            addCandidate(out, std::move(v), name, held);
        };
        for (const int k : offsets) {
            if (k >= screen) continue;
            for (const int period : cadences) addSpam(k, period);
        }
        for (int k = screen; k < H; k += std::max(1, tick(48))) addSpam(k, cadences.front());
    }

    // Random scripts: a handful of toggles and taps at random ticks. More of
    // them the more often this tick has been visited.
    uint32_t visits = 0;
    if (auto it = m_visits.find(m_decision.tick); it != m_visits.end()) visits = it->second;
    const int randomBase = cfg.effort <= 0 ? 16 : cfg.effort == 1 ? 40 : 100;
    const int randoms = randomBase * (1 + (int)std::min<uint32_t>(visits, 4) + std::min(m_decision.level, 4));  // more at a widened spot
    std::uniform_int_distribution<int> tickDist(0, H - 1);
    std::uniform_int_distribution<int> countDist(1, 6);
    std::uniform_int_distribution<int> kindDist(0, 9);
    // GucciBot (docs/ROUTE_ENGINE_PLAN.md step 1c): seeded from the level,
    // the tick and the visit instead of random_device, so the same spot gets
    // the same random ideas on every run - a run can be repeated, and a fix
    // compared with the run before it.
    {
        uint64_t seed = 0x9E3779B97F4A7C15ull ^ (m_decision.tick * 0xBF58476D1CE4E5B9ull) ^ ((uint64_t)visits << 40);
        if (auto* pl = PlayLayer::get(); pl && pl->m_level)
            seed ^= (uint64_t)(uint32_t)pl->m_level->m_levelID.value() * 0x94D049BB133111EBull;
        m_rng.seed((std::mt19937::result_type)(seed ^ (seed >> 29)));
    }
    for (int r = 0; r < randoms; r++) {
        auto v = base();
        const int n = countDist(m_rng);
        std::vector<int> at;
        for (int i = 0; i < n; i++) at.push_back(tickDist(m_rng));
        std::sort(at.begin(), at.end());
        bool state = held;
        size_t ai = 0;
        for (int t = 0; t < H; t++) {
            TickInput in{0, state};
            while (ai < at.size() && at[ai] == t) {
                const int kind = kindDist(m_rng);
                if (kind < 4 && cfg.holdInputs) {
                    // toggle
                    if (!state) in.presses = (uint8_t)std::min(2, in.presses + 1);
                    state = !state;
                    in.held = state;
                } else if (kind < 8 || !cfg.doubleClicks) {
                    in.presses = (uint8_t)std::min(2, in.presses + 1);
                    state = false;
                    in.held = false;
                } else {
                    in.presses = 2;
                    state = false;
                    in.held = false;
                }
                ai++;
            }
            v[(size_t)t] = in;
        }
        std::snprintf(name, sizeof(name), "random #%d", r + 1);
        addCandidate(out, std::move(v), name, held);
    }
}

// The player as the card's protocol carries it.
static absense::gpu::PlayerState cardPlayer(const Trajectory::StartState& st, double tps, bool held) {
    absense::gpu::PlayerState ps{};
    ps.x = st.x;
    ps.y = st.y;
    ps.yVelocity = st.yVelocity;
    ps.gravity = st.gravity;
    ps.gravityMod = st.gravityMod;
    ps.yStart = st.yStart;
    ps.playerSpeed = st.playerSpeed;
    ps.speedMultiplier = st.speedMultiplier;
    ps.vehicleSize = st.vehicleSize;
    ps.dt = (float)(1.0 / tps);
    ps.mode = (uint32_t)st.mode;
    ps.upsideDown = st.upsideDown ? 1u : 0u;
    ps.onGround = st.onGround ? 1u : 0u;
    ps.held = held ? 1u : 0u;
    return ps;
}

// The graphics card runs a simplified model of the game over tens of
// thousands of ideas at once - far more than the simulation could try in a
// whole decision - and says how long each one lasted. It decides nothing:
// the best few come back as ordinary candidates and the game's own physics
// judges them like any other, so a wrong answer costs a little time.
int AbsensePathfinder::buildGpuCandidates(Decision& d) {
    auto& client = absense::gpu::Client::get();
    if (!client.enabled()) return 0;
    auto* pl = PlayLayer::get();
    if (!pl) return 0;

    Trajectory::StartState st;
    if (m_probe.active) {
        const Start* kept = startAt(m_probe.tick);
        if (!kept || !kept->sim) return 0;
        st = Trajectory::startState(*kept->sim, d.player2);
    } else if (m_ahead.active && m_ahead.start) {
        st = Trajectory::startState(*m_ahead.start, d.player2);
    } else {
        st = Trajectory::liveState(pl, !d.player2);
    }

    const double tps = Bot::get()->updater().getTps();
    // The game's own x a tick (absense::gpu::unitsPerSecond): speedMultiplier is already the game's x velocity
    // constant, so multiplying it by 5.978 again put the card's reach about six times too short.
    const float perTick = absense::gpu::unitsPerSecond(st.playerSpeed) * (float)(1.0 / tps);
    client.sendLevel(pl, st.x, st.x + perTick * (float)d.H + 120.0f, currentTick(), (uint32_t)d.H);

    absense::gpu::PlayerState ps = cardPlayer(st, tps, d.held);
    // A kept start or a decision made ahead stands at another tick than the
    // slice's objects were placed at: what is on the move is carried that far
    // as well, exactly as the exact simulation carries it (MovingObjects::origin).
    ps.moveOrigin = (int32_t)((int64_t)d.tick - (int64_t)client.levelTick());

    const auto& cfg = SLSettings::get()->pathfinder;
    uint32_t want = std::clamp<uint32_t>(cfg.gpuScripts, 1000, 200000);
    // The setting is the least a round scores. A round of a few thousand
    // takes the card a millisecond or two and it then sits idle for the rest
    // of the decision, so a round that got further is followed by a bigger
    // one - filling half of this slice's budget, and never more than twice
    // the setting, so no stop can cost a multiple of what it used to.
    if (d.gpuGained && client.lastCount() >= 1000 && client.lastMs() > 0.0) {
        const double targetMs = kGpuTargetMs;
        const double fits = targetMs / client.lastMs() * (double)client.lastCount();
        want = (uint32_t)std::clamp(fits, (double)want, (double)want * 2.0);
    }
    // Only ask the card about the stretch it can judge. A run that crosses a
    // dual, solo or teleport portal, a teleport or custom orb, or a gravity,
    // rotation or teleport trigger is scored by the wrong physics from there on.
    uint32_t H = (uint32_t)d.H;
    {
        const float stopX = client.nextUnknown(st.x + 30.0f);
        if (stopX < 1.0e30f && perTick > 0.0f) {
            const uint32_t reach = (uint32_t)std::max(0.0f, (stopX - st.x) / perTick);
            // Too little in front of it to tell one idea from another: every
            // one of ten thousand would come back with the same number, and
            // the forty-eight the exact simulation then pays for would be a
            // coin toss. Leave the card out of this decision.
            if (reach < 96u) return 0;
            H = std::min<uint32_t>(reach, H);  // never clamp with lo > hi
        }
    }
    using absense::gpu::Script;
    using absense::gpu::Result;

    // What an idea can do next, in the order the search likes them.
    const bool flying = st.mode == Trajectory::kModeShip || st.mode == Trajectory::kModeDart ||
                        st.mode == Trajectory::kModeBird || st.mode == Trajectory::kModeSwing;
    std::vector<uint32_t> actions;
    if (flying) {
        actions = {absense::gpu::kEventHold, absense::gpu::kEventRelease};
    } else {
        actions = {absense::gpu::kEventTap, absense::gpu::kEventHold, absense::gpu::kEventRelease};
    }
    if (cfg.doubleClicks) actions.push_back(absense::gpu::kEventDouble);
    actions.push_back(absense::gpu::kEventOrb);

    // A beam: a round of ideas is scored, the best few are kept, and every
    // one of them is tried again with one more jump on the end. Several rounds
    // of it, so a spot needing several timed inputs in a row can come out of
    // the card in one decision - a single-event idea never could. One round
    // per slice, so a big batch never costs the frame it lands in.
    using Beam = Decision::GpuIdea;
    // Up to what a script holds: three rounds made three-input ideas at most,
    // and a UFO, ship or orb stretch over the horizon needs more. The three
    // rounds of old always run (a round more a level at a widened spot); past
    // them only while a round gets clearly further and the card is cheap.
    const int rounds = (int)absense::gpu::kMaxEvents;
    if (d.gpuRound == 0) {
        d.gpuBeam.clear();
        d.gpuBest.clear();
        // The root has not been scored, so it is given the whole horizon to
        // sweep. Giving it 0 made the first round place its one input in
        // ticks 0..47 only - 24 ms of play at 2000 TPS - and spend the other
        // nine thousand seven hundred ideas of the round on random hashes.
        d.gpuBeam.push_back(Beam{Script{absense::gpu::kEvents, 0, 0, 0, {}}, (uint32_t)d.H, 0.0f});
    }
    std::vector<Beam>& beam = d.gpuBeam;
    std::vector<Beam>& best = d.gpuBest;

    std::vector<Script> pool;
    std::vector<Result> results;
    {
        const int round = d.gpuRound;
        pool.clear();
        pool.reserve(want);
        // Carrying on unchanged is always in the first round.
        if (round == 0) pool.push_back(Script{absense::gpu::kKeep, 0, 0, 0, {}});

        for (const Beam& parent : beam) {
            // A random script's inputs live in its seed: giving it an event
            // list would throw them away, and the child would be a bare tap
            // rather than the parent with one more jump on the end. It still
            // competes as it is.
            if (parent.script.kind != absense::gpu::kEvents && parent.script.kind != absense::gpu::kKeep) continue;
            const uint32_t from = parent.script.count == 0
                                      ? 0u
                                      : absense::gpu::eventTick(parent.script.events[parent.script.count - 1]) + 2u;
            // Every tick from where the parent leaves off to where it died,
            // a little past it, thinned out when there are many parents.
            const uint32_t to = std::min(H, parent.survived + 48u);
            if (from >= to) continue;
            const uint32_t span = to - from;
            const uint32_t perParent = std::max<uint32_t>(1, want / std::max<size_t>(beam.size(), 1) / (uint32_t)actions.size());
            // Rounded up: a span of 4000 with room for 1600 starts asked for
            // 2000 of them and the sweep was cut off four fifths of the way.
            const uint32_t per = std::max<uint32_t>(perParent, 1);
            const uint32_t step = std::max<uint32_t>(1, (span + per - 1) / per);
            for (uint32_t t = from; t < to && pool.size() < want; t += step) {
                for (const uint32_t action : actions) {
                    if (pool.size() >= want) break;
                    Script next = parent.script;
                    if (next.count >= absense::gpu::kMaxEvents) break;
                    next.kind = absense::gpu::kEvents;
                    next.events[next.count++] = absense::gpu::makeEvent(t, action);
                    pool.push_back(next);
                }
            }
        }
        // The rest of the round is random sequences, so nothing is missed by
        // the beam being narrow.
        const uint32_t base = m_gpuSeed * 1000003u;
        m_gpuSeed++;
        for (uint32_t seed = 0; pool.size() < want; seed++) {
            pool.push_back(Script{absense::gpu::kRandom, base + seed, 1 + (seed % 6), 0, {}});
        }

        if (!client.score(ps, H, pool, results)) {
            if (!m_gpuWarned) {
                m_gpuWarned = true;
                log("graphics card search not used: %s", client.message().empty() ? "no answer" : client.message().c_str());
            }
            d.gpuRound = rounds;
            return 0;
        }
        m_stats.gpuScripts += pool.size();

        std::vector<uint32_t> order(results.size());
        for (uint32_t i = 0; i < order.size(); i++) order[i] = i;
        const size_t keep = std::min<size_t>(order.size(), 48);
        std::partial_sort(order.begin(), order.begin() + keep, order.end(), [&](uint32_t a, uint32_t b) {
            if (results[a].survived != results[b].survived) return results[a].survived > results[b].survived;
            return results[a].x > results[b].x;
        });
        // The best of every round so far, not only of this one: a round that
        // extends the beam can do worse than the one before it.
        for (size_t k = 0; k < keep; k++) {
            best.push_back(Beam{pool[order[k]], results[order[k]].survived, results[order[k]].x});
        }
        std::stable_sort(best.begin(), best.end(), [](const Beam& a, const Beam& b) {
            if (a.survived != b.survived) return a.survived > b.survived;
            // Lasting as long: fewer inputs (a random script's are in its seed, so it counts as full).
            const uint32_t ia = a.script.kind == absense::gpu::kRandom ? absense::gpu::kMaxEvents : a.script.count;
            const uint32_t ib = b.script.kind == absense::gpu::kRandom ? absense::gpu::kMaxEvents : b.script.count;
            return ia < ib;
        });
        if (best.size() > 48) best.resize(48);
        // The next beam: the best of the scripts that can be extended (event
        // lists and "keep"), whatever the random ones did - a random one in
        // the beam only ever produced a bare single tap.
        std::vector<uint32_t> extendable;
        for (uint32_t i = 0; i < results.size(); i++) {
            if (pool[i].kind == absense::gpu::kEvents || pool[i].kind == absense::gpu::kKeep) extendable.push_back(i);
        }
        const size_t beamKeep = std::min<size_t>(extendable.size(), 24);
        std::partial_sort(extendable.begin(), extendable.begin() + (std::ptrdiff_t)beamKeep, extendable.end(),
                          [&](uint32_t a, uint32_t b) {
                              if (results[a].survived != results[b].survived) return results[a].survived > results[b].survived;
                              return results[a].x > results[b].x;
                          });
        m_stats.gpuBatches++;
        if (d.gpuRound == 0) d.gpuFirstMs = client.lastMs();
        d.gpuMs += client.lastMs();
        d.gpuRound++;
        const uint32_t peak = best.empty() ? 0u : best[0].survived;
        const uint32_t gain = peak > d.gpuPeak ? peak - d.gpuPeak : 0u;
        d.gpuPeak = std::max(d.gpuPeak, peak);
        d.gpuGained = gain > 0u;
        // Another round unless something already lasts the whole horizon: the
        // three of old always (a round more a level at a widened spot, never
        // more for a decision made ahead, whose plan is running out), and past
        // them only while the last round got clearly further and the rounds
        // together still cost little - a peak creeping up a few ticks a round
        // at every stop of a repair is exactly the slowness to avoid.
        const int least = m_ahead.active ? 3 : 3 + std::min(d.level, 3);
        const uint32_t minGain = std::max<uint32_t>(12u, H / 32u);
        const bool gaining = !m_ahead.active && gain >= minGain && d.gpuMs < std::max(3.0 * d.gpuFirstMs, 30.0);
        const bool more = d.gpuRound < rounds && peak < H && (d.gpuRound < least || gaining);
        if (more) {
            beam.clear();
            for (size_t k = 0; k < beamKeep; k++) {
                beam.push_back(Beam{pool[extendable[k]], results[extendable[k]].survived, results[extendable[k]].x});
            }
            if (beam.empty()) beam.push_back(Beam{Script{absense::gpu::kEvents, 0, 0, 0, {}}, (uint32_t)d.H, 0.0f});
            return -1;  // the next slice runs it
        }
        d.gpuRound = rounds;
    }

    if (best.empty()) return 0;

    // The best of them go in for a first cheap look (see the Gpu stage).
    size_t added = 0;
    char name[64];
    for (const Beam& b : best) {
        if (added >= 48) break;
        std::vector<TickInput> inputs((size_t)d.H, TickInput{0, d.held});
        uint32_t held = d.held ? 1u : 0u;
        const uint32_t startHeld = held;
        // The card was asked about the front of the plan; the script itself
        // still has to cover all of it, or its tail would be an accident of
        // where the card stopped looking rather than part of the idea.
        for (uint32_t t = 0; t < (uint32_t)d.H; t++) {
            const uint32_t presses = absense::gpu::scriptInput(b.script, t, startHeld, held);
            inputs[t].presses = (uint8_t)std::min<uint32_t>(presses, 2);
            inputs[t].held = held != 0;
        }
        std::snprintf(name, sizeof(name), "card (%u jumps, lasts %u)", (unsigned)b.script.count, (unsigned)b.survived);
        addCandidate(d.candidates, std::move(inputs), name, d.held);
        d.candidates.back().screen = true;
        // What the card made of it over the whole horizon, for the ties the
        // cheap look leaves behind (see the Gpu and Rest stages).
        d.candidates.back().card = (int)b.survived;
        added++;
    }
    return (int)added;
}

// The mod's own ideas on the card: every one of them spelled out tick by
// tick and run over the whole horizon by the card's simplified model. What
// comes back only breaks ties among ideas the exact short look could not tell
// apart - the exact simulation still runs and judges every one of them, so a
// wrong answer here costs nothing but the order they are tried in.
void AbsensePathfinder::scoreOnCard(Decision& d, const std::vector<size_t>& which) {
    auto& client = absense::gpu::Client::get();
    if (!client.enabled() || which.empty()) return;
    auto* pl = PlayLayer::get();
    if (!pl) return;
    const Trajectory::StartState st = decisionState(d);
    const double tps = Bot::get()->updater().getTps();
    const float perTick = absense::gpu::unitsPerSecond(st.playerSpeed) * (float)(1.0 / tps);
    client.sendLevel(pl, st.x, st.x + perTick * (float)d.H + 120.0f, currentTick(), (uint32_t)d.H);
    // Only as far as the card's model holds (see buildGpuCandidates).
    uint32_t H = (uint32_t)d.H;
    const float stopX = client.nextUnknown(st.x + 30.0f);
    if (stopX < 1.0e30f && perTick > 0.0f) {
        H = std::min<uint32_t>(H, (uint32_t)std::max(0.0f, (stopX - st.x) / perTick));
    }
    // Too little in front of them to tell one from another.
    if (H < 96u) return;
    absense::gpu::PlayerState ps = cardPlayer(st, tps, d.held);
    ps.moveOrigin = (int32_t)((int64_t)d.tick - (int64_t)client.levelTick());

    const uint32_t wordsPerScript = (H + 7) / 8;
    // A batch is a pipe transfer and a wait inside this slice: four megabytes
    // of it at most. Every one of them or none - scoring a part of a tied set
    // would leave the rest without the key the sorts below rank by, and "equal
    // to everything it did not score" is not an order at all (a std::sort
    // handed one is free to walk off the end of the list).
    const size_t most = std::max<size_t>(64, (1u << 20) / std::max<uint32_t>(wordsPerScript, 1u));
    if (which.size() > most) return;
    const size_t count = which.size();
    std::vector<uint32_t> words(count * wordsPerScript, 0u);
    for (size_t k = 0; k < count; k++) {
        const std::vector<TickInput>& in = d.candidates[which[k]].inputs;
        bool held = d.held;
        for (uint32_t t = 0; t < H; t++) {
            uint32_t presses = 0;
            if (t < in.size()) {
                presses = in[t].presses;
                held = in[t].held;
            }
            absense::gpu::packRawTick(words.data() + k * wordsPerScript, t, presses, held);
        }
    }
    std::vector<absense::gpu::Result> results;
    if (!client.scoreRaw(ps, H, (uint32_t)count, words, results)) {
        if (!m_gpuWarned) {
            m_gpuWarned = true;
            log("graphics card search not used: %s", client.message().empty() ? "no answer" : client.message().c_str());
        }
        return;
    }
    m_stats.gpuBatches++;
    m_stats.gpuScripts += count;
    for (size_t k = 0; k < count; k++) d.candidates[which[k]].card = (int)results[k].survived;
}

Trajectory::StartState AbsensePathfinder::decisionState(const Decision& d) {
    if (m_probe.active) {
        const Start* kept = startAt(m_probe.tick);
        if (kept && kept->sim) return Trajectory::startState(*kept->sim, d.player2);
    }
    if (m_ahead.active && m_ahead.start) return Trajectory::startState(*m_ahead.start, d.player2);
    return Trajectory::liveState(PlayLayer::get(), !d.player2);
}

// Scripts made by steering the simulated player through what is ahead
// (see Trajectory::steer): with a short look-ahead it hugs walls and
// switches late, with a long one it switches early - a wave corridor, a
// ship under a ceiling, a UFO through spikes all come out of these. The
// steering itself runs when the idea is evaluated.
void AbsensePathfinder::buildSteeredCandidates(std::vector<Candidate>& out, bool held, int horizon) {
    (void)held;
    (void)horizon;
    const double tps = Bot::get()->updater().getTps();
    const double scale = std::max(1.0, tps / 240.0);
    static constexpr int kLookaheads[] = {2, 4, 8, 16, 32, 64};
    const int effort = SLSettings::get()->pathfinder.effort;
    char name[64];
    for (int base : kLookaheads) {
        if (effort <= 0 && (base == 4 || base == 16 || base == 64)) continue;
        const int lookahead = std::max(1, (int)std::lround(base * scale));
        Candidate c;
        std::snprintf(name, sizeof(name), "steer %d", lookahead);
        c.name = name;
        c.steer = lookahead;
        out.push_back(std::move(c));
    }
    // (The steers that held a height once they flew are gone, 2026-10-21: on
    // a wave, holding a height is a press every other tick - 120 clicks a
    // second at 240 TPS, a straight line no person flies (Nigel). A gap at a
    // given height is the route's to aim for: its ideas go to the gate's band.)
}

// The script the branching search found (see Trajectory::search), once it
// has run: judged like any other by running it.
void AbsensePathfinder::addSearchCandidate(std::vector<Candidate>& out, bool held, int horizon, const RunResult& r,
                                    std::vector<TickInput> script) {
    m_stats.simulatedTicks += (uint64_t)std::max(0, r.simulated);
    m_stats.branches += (uint64_t)std::max(0, r.branches);
    if (script.empty()) return;
    const TickInput last = script.back();
    while ((int)script.size() < horizon) script.push_back({0, last.held});
    addCandidate(out, std::move(script), "search", held);
    out.back().claimed = r.complete ? horizon : r.survived;
    if (r.dualDeath && r.died) m_stats.dualDeaths++;
}

bool AbsensePathfinder::trimStep(Decision& d) {
    auto* pl = PlayLayer::get();
    Candidate& c = d.chosen;
    // Forced short only because a death follows the safe stretch is still
    // worth trimming; forced INTO the death (forcedCommit = survived + 1)
    // is not - that plan is not a way past anything.
    if (!pl || c.inputs.empty() || (d.forcedCommit > 0 && d.forcedCommit > c.survived)) return true;
    const int H = d.H;
    const bool held = d.held;
    // GucciBot (2026-10-23): the ticks that will really be played. In realtime
    // a plan that lasts the whole horizon is committed for two thirds of it
    // (the commit in decide), past the window the next decision starts from,
    // so the trim looks that far too: it stopped at the window, and the
    // committed half past it went out with every click in it - ToE2's busiest
    // second (198 presses of orb spam) began on the window's last tick.
    // Worked out once, from the idea as chosen, so every slice sees the same.
    if (d.trimWindow <= 0) {
        int w = d.window;
        if (!d.flying && !c.complete && SLSettings::get()->pathfinder.smooth && c.survived >= H)
            w = std::max(w, std::min((2 * H) / 3, c.survived - d.margin));
        d.trimWindow = std::max(1, w);
    }
    const int window = std::max(1, std::min(d.trimWindow, (int)c.inputs.size()));
    // How far a try has to hold up: the bar this decision applied (d.need) and
    // enough past the ordinary commit for it not to shrink (that one is
    // min(K, survived - margin)). Past that a try is look-ahead the next
    // decision makes again - and at 2000 TPS that was a whole horizon a try,
    // up to ninety-six of them. It is not the last word on any of them: what
    // the trim ends with is run over the whole horizon once below, and only
    // kept if it gets as far there as the idea did, so the realtime commit
    // (two thirds of the horizon, further than this cap) is covered as well.
    // ... and a plan that reaches the end of the level past this cap can never
    // be seen to reach it by a try that stops at the cap: no variant is ever as
    // good, nothing is trimmed, and the pass spends up to trimMax runs proving
    // it. That one gets the whole horizon, where a try that still completes
    // says so and the settle run below is neither possible nor needed.
    // (GucciBot: past the trim's own window, which can be longer than K now.)
    const int trimTo = c.complete ? H : std::min(H, std::max(d.need, std::max(d.K, window) + d.margin));

    // One try of a change, the same for both passes below: the variant is run
    // as far as trimTo and takes the script's place when it does as well - it
    // reaches the end of the level, or it lasts as long, up to trimTo. This is
    // the only way a change goes in: a calmer script that gets less far is
    // never taken.
    auto tryTake = [&](std::vector<TickInput>& variant) {
        d.scratchTrace.clear();
        const RunResult r = runFor(d, variant, trimTo, &d.scratchTrace);
        m_stats.simulations++;
        m_stats.simulatedTicks += (uint64_t)std::max(0, r.survived);
        const bool asGood = r.complete ? true : (!c.complete && r.survived >= std::min(c.survived, trimTo));
        if (!asGood) return false;
        c.inputs = std::move(variant);
        // Measured, except where the try only reached the cap - that one is
        // settled by the whole-horizon run below. Where the cap is the
        // horizon there is no such run and nothing to settle: reaching it
        // is the whole answer, and holding on to the old figure would
        // understate an idea the trim made last longer.
        if (r.complete || r.survived < trimTo || trimTo >= H) c.survived = r.survived;
        c.complete = r.complete;
        d.bestTrace.swap(d.scratchTrace);  // the trimmed script's own samples
        d.bestTraceFor = -1;               // it is the chosen one's now, not a candidate's
        d.bestTraceTick = currentTick();
        return true;
    };

    // ---- GucciBot (2026-12-29), clicking like a person: first every click
    // that changes nothing about the way. Under the rules an orb spam idea is
    // a click as often as they allow, most of them in the air, and the passes
    // below only know taps of a tick or two. All the clicks out at once; where
    // the run first leaves the idea's own way, the last click taken out before
    // that goes back in, and again: one run for each click the way needs. What
    // is left goes the same way to the last tick, so nothing else changes.
    if (m_clicks.on() && !d.handDone) {
        struct Click {
            int down, up;
        };
        std::vector<Click> clicks;  // (the one that is down already stays)
        bool down = held;
        for (int i = 0; i < (int)c.inputs.size(); i++) {
            const bool now = c.inputs[(size_t)i].held;
            if (now && !down) clicks.push_back({i, (int)c.inputs.size()});
            if (!now && down && !clicks.empty()) clicks.back().up = i;
            down = now;
        }
        if (clicks.empty()) d.handDone = true;
        if (!d.handDone && !d.guideHaveRef) {
            if (!mayWork()) return false;  // more next time
            d.guideRef.clear();
            (void)runFor(d, c.inputs, H, &d.guideRef);
            m_stats.simulations++;
            d.guideHaveRef = true;
        }
        const auto needed = [&](int at) { return std::find(d.handKept.begin(), d.handKept.end(), at) != d.handKept.end(); };
        // The script without the clicks that began before `end` and aren't needed.
        const auto without = [&](int end, int& out) {
            std::vector<TickInput> variant = c.inputs;
            out = 0;
            for (const Click& k : clicks) {
                if (k.down >= end || needed(k.down)) continue;
                for (int t = k.down; t < k.up; t++) variant[(size_t)t] = TickInput{0, false};
                out++;
            }
            return variant;
        };
        // The first tick it isn't where the idea is (-1: it goes the same way).
        const auto leaves = [&](const std::vector<TickInput>& variant) {
            d.scratchTrace.clear();
            const RunResult r = runFor(d, variant, H, &d.scratchTrace);
            m_stats.simulations++;
            m_stats.simulatedTicks += (uint64_t)std::max(0, r.survived);
            const auto &ref = d.guideRef, &got = d.scratchTrace;
            const size_t n = std::min(ref.size(), got.size());
            for (size_t k = 0; k < n; k++)
                if (std::fabs(ref[k].x - got[k].x) > 0.001f || std::fabs(ref[k].y - got[k].y) > 0.001f ||
                    ref[k].dead != got[k].dead)
                    return (int)k;
            return ref.size() == got.size() ? -1 : (int)n;
        };
        while (!d.handDone) {
            int out = 0;
            std::vector<TickInput> variant = without(d.handEnd, out);
            if (out == 0) {
                d.handDone = true;
                break;
            }
            if (!mayWork()) return false;  // more next time, the same try
            d.handTries++;
            const int at = leaves(variant);
            if (at < 0) {
                c.inputs = std::move(variant);
                d.chosenRaw = c.inputs;  // the same way: this is the idea now
                d.trimmed += out;
                d.handDone = true;
                break;
            }
            int back = -1;
            for (const Click& k : clicks)
                if (k.down <= at && k.down < d.handEnd && !needed(k.down)) back = k.down;
            if (back < 0 || d.handEnd != INT_MAX) {
                d.handDone = true;  // nothing taken out explains it
                break;
            }
            d.handKept.push_back(back);
            // Out of tries: what came out before that click is known to change nothing.
            if (d.handTries >= 40) d.handEnd = back;
        }
        d.guideHaveRef = false;  // the passes below run their own, as far as they look
    }

    // ---- The taps first, in chunks. A tap here is a press that leaves the
    // button as it found it: within its own tick (a tap, a double, a re-press
    // while holding), or on the next tick by a plain release (a press that
    // takes it down and lets go a tick later - the unit orb spam is made of).
    // Taking one out leaves the button as it was in every other tick, so any
    // set of them can go together, and the ones left are still taps.
    //   One switch at a time (the pass below) a run of spam mostly survived:
    // a 120-tick commit of orb spam is sixty taps and a hundred and twenty
    // switches, and that pass stops at 96 tries (ToE2 at 85% had 240 presses
    // in its busiest second, one every tick at 240 TPS). So first all of the
    // taps at once; where the copy does not get as far without them, halves,
    // then quarters and so on (delta debugging), keeping every chunk whose
    // removal holds up. Down to chunks of two: a single tap is the switch
    // pass's, which tries each one on its own anyway.
    //   A chunk goes on tryTake's test and nothing else, so no press the copy
    // needs is taken out. The tries come in one fixed order, each size's
    // chunks left to right; the clock only decides which slice the next one
    // runs in, and where the pass is up to lives in the Decision. (A route
    // drive's plan never gets here: the trim is skipped for it, see decide.)
    // ---- Before the chunks: the taps the path needs, found by the path itself.
    // A press in a corridor of orbs matters on the tick the copy is on one (or
    // takes off the ground) and nowhere else, so in the spam that crosses it
    // the needed ones are spread out - one in every few - and every chunk of
    // any size holds one: ToE2's blue-orb run kept 198 presses in a second
    // through the chunks. So: every tap out at once and the run compared
    // with the script's own run, tick for tick; where it first leaves that
    // path, the last tap taken out at or before that tick goes back in, and
    // again, until the script with only those taps does as well (tryTake) or
    // the tries run out - one run for each tap the path needs. Nothing goes
    // in unless it passes tryTake, so the most this costs is its tries.
    // ---- GucciBot (2026-10-23), before everything: a spam of taps thinned by
    // its own path. An orb spam idea presses on every tick, and in its run a
    // press does something on two kinds of tick only - the one an orb is used
    // on (TraceSample::ring), and one the copy stands on the ground (a jump,
    // a gravity flip, a teleport); every other press is pressed in the air
    // with nothing to touch. Clubstep's busiest second was an orb spam
    // committed for 320 ticks, 240 presses, and the passes below - which have
    // to find the needed presses one try at a time - ran out of tries well
    // before the dozen or so its orbs need. So: every other tap out at once,
    // once, on tryTake's test like everything else. Flying, where a press can
    // matter on any tick, every tap is tried out instead (see below).
    if (!d.spamDone) {
        if (window < 16) {
            d.spamDone = true;
        } else {
            if (!d.guideHaveRef) {
                if (!mayWork()) return false;  // more next time
                d.guideRef.clear();
                (void)runFor(d, c.inputs, trimTo, &d.guideRef);
                m_stats.simulations++;
                d.guideHaveRef = true;
            }
            d.spamDone = true;
            const auto& ref = d.guideRef;
            std::vector<TickInput> variant = c.inputs;
            int dropped = 0;
            for (int i = 1; i < window && (size_t)i < ref.size(); i++) {
                const TickInput& in = c.inputs[(size_t)i];
                if (in.presses == 0) continue;
                const bool before = c.inputs[(size_t)i - 1].held;
                // A tap, as the passes below have it: the button left as it was
                // found, within the tick or by a plain release on the next.
                const bool tap = in.held == before || (!before && (size_t)i + 1 < c.inputs.size() &&
                                                       c.inputs[(size_t)i + 1].presses == 0 &&
                                                       !c.inputs[(size_t)i + 1].held);
                if (!tap) continue;
                // ref[i] is the state after input i, ref[i - 1] the state it met.
                // (Flying, every tap is tried out: a ship's or a wave's spam is
                // taps that come and go inside a tick, which can do nothing at
                // all - Clubstep's busiest second on -hf was a ship's orb spam,
                // 230 presses. tryTake says whether they did.)
                if (!d.flying && (ref[(size_t)i].ring || ref[(size_t)i - 1].onGround)) continue;
                if (ref[(size_t)i].dead) continue;
                variant[(size_t)i] = TickInput{0, before};
                dropped += in.presses;
            }
            if (dropped >= 8 && !isTabu(d.tick, variant, d.player2)) {
                if (!mayWork()) {
                    d.spamDone = false;  // the same try next time
                    return false;
                }
                if (tryTake(variant)) {
                    d.trimmed += dropped;
                    d.guideHaveRef = false;  // the script changed: its own run is another now
                    m_stats.spamThinned++;
                    m_stats.spamDropped += (uint64_t)dropped;
                } else {
                    m_stats.spamFailed++;
                }
            }
        }
    }

    // ---- First of all: runs of taps held down instead. A cube or robot that
    // lands with the button down jumps at once, which is all a press on every
    // other tick does for it: Clubstep's mini cube bounced along the top
    // blocks on 140 presses a second where one held press does the same. No
    // pass below can find that - they only take presses out, and every one of
    // those presses is a jump. A run is taps no more than three ticks apart,
    // eight or more of them; held from its first tap through its last, with
    // the script as it was after that. All the runs at once first, then each
    // on its own, every try on tryTake's test - so where only a fresh press
    // does it (an orb), the run stays as it was.
    if (!d.holdDone) {
        if (d.holdRuns.empty() && !d.holdAll) {
            int start = -1, last = -1, count = 0;
            auto close = [&]() {
                if (count >= 8) d.holdRuns.push_back({start, last});
                start = -1;
                count = 0;
            };
            for (int i = 0; i < window; i++) {
                const TickInput& in = c.inputs[(size_t)i];
                if (in.presses == 0) continue;
                const bool before = i == 0 ? held : c.inputs[(size_t)i - 1].held;
                const bool tap = in.held == before || (!before && (size_t)i + 1 < c.inputs.size() &&
                                                       c.inputs[(size_t)i + 1].presses == 0 &&
                                                       !c.inputs[(size_t)i + 1].held);
                if (!tap) {
                    close();
                    continue;
                }
                if (start >= 0 && i - last > 3) close();
                if (start < 0) start = i;
                last = i;
                count++;
            }
            close();
            if (d.holdRuns.empty()) d.holdDone = true;
        }
        // One run held down: a press where it starts (none if the button is
        // down already), down through its last tap's tick, and the script's
        // own state from the tick after.
        auto holdRun = [&](std::vector<TickInput>& v, std::pair<int, int> run) {
            const bool before = run.first == 0 ? held : c.inputs[(size_t)run.first - 1].held;
            v[(size_t)run.first] = TickInput{(uint8_t)(before ? 0 : 1), true};
            for (int t = run.first + 1; t <= run.second && (size_t)t < v.size(); t++) v[(size_t)t] = TickInput{0, true};
        };
        auto pressesIn = [&](std::pair<int, int> run) {
            int n = 0;
            for (int t = run.first; t <= run.second && (size_t)t < c.inputs.size(); t++) n += c.inputs[(size_t)t].presses;
            return n;
        };
        // The next run, one by one: its fresh presses start over.
        auto nextRun = [&]() {
            d.holdAt++;
            d.holdRepress.clear();
            d.holdRefine = 0;
        };
        while (!d.holdDone) {
            std::vector<TickInput> variant = c.inputs;
            int dropped = 0;
            if (!d.holdAll) {
                for (const auto& run : d.holdRuns) {
                    holdRun(variant, run);
                    dropped += pressesIn(run) - 1;
                }
            } else {
                // (A single run is tried here too: on its own, with its fresh
                // presses put back, it can hold up where the all-at-once try
                // - the same script, without them - did not.)
                if (d.holdAt >= d.holdRuns.size()) {
                    d.holdDone = true;
                    break;
                }
                const auto run = d.holdRuns[d.holdAt];
                holdRun(variant, run);
                // The fresh presses put back so far: a press while held is a
                // release and a press inside the tick, as the game takes it.
                for (const int t : d.holdRepress) variant[(size_t)t] = TickInput{1, true};
                dropped = pressesIn(run) - 1 - (int)d.holdRepress.size();
                if (!d.guideHaveRef) {
                    // The script's own run, to see where a try leaves it.
                    if (!mayWork()) return false;
                    d.guideRef.clear();
                    (void)runFor(d, c.inputs, trimTo, &d.guideRef);
                    m_stats.simulations++;
                    d.guideHaveRef = true;
                }
            }
            if (isTabu(d.tick, variant, d.player2)) {
                if (!d.holdAll) d.holdAll = true;
                else nextRun();
                continue;
            }
            if (!mayWork()) return false;  // more next time, the same try
            const bool took = tryTake(variant);
            if (took) {
                d.trimmed += std::max(0, dropped);
                d.guideHaveRef = false;  // the script changed: its own run is another now
            }
            if (!d.holdAll) {
                d.holdAll = true;
                if (took) {
                    d.holdDone = true;  // every run held: nothing left to try one by one
                    m_stats.holdAll++;
                }
                continue;
            }
            if (took) {
                if (d.holdRepress.empty()) {
                    m_stats.holdAsIs++;
                } else {
                    m_stats.holdRefined++;
                    m_stats.holdPutBack += d.holdRepress.size();
                }
                m_stats.holdRuns++;
                nextRun();
                continue;
            }
            // Held down whole (or with the presses put back so far) the run
            // does not do as well. Where the try first leaves the script's
            // own path, the run's latest press at or before that tick comes
            // back - fresh presses where the path needs them (an orb), the
            // button held for the rest (the landings). Eight tries a run.
            const auto run = d.holdRuns[d.holdAt];
            if (!d.guideHaveRef || d.holdRefine >= 8) {
                m_stats.holdRuns++;
                m_stats.holdCapped++;
                nextRun();
                continue;
            }
            const auto& ref = d.guideRef;
            const auto& got = d.scratchTrace;
            size_t first = std::min(ref.size(), got.size());
            for (size_t k = 0; k < std::min(ref.size(), got.size()); k++) {
                if (std::fabs(ref[k].x - got[k].x) > 0.01f || std::fabs(ref[k].y - got[k].y) > 0.01f ||
                    ref[k].dead != got[k].dead) {
                    first = k;
                    break;
                }
            }
            int back = -1;
            for (int t = std::min((int)first, run.second); t > run.first; t--) {
                if (c.inputs[(size_t)t].presses == 0) continue;
                if (std::find(d.holdRepress.begin(), d.holdRepress.end(), t) != d.holdRepress.end()) continue;
                back = t;
                break;
            }
            if (back < 0) {
                m_stats.holdRuns++;
                m_stats.holdUnexplained++;
                nextRun();  // nothing in the run explains it
                continue;
            }
            d.holdRepress.push_back(back);
            d.holdRefine++;
        }
    }

    if (!d.guideDone) {
        std::vector<int> taps;  // as the chunk pass below has them
        for (int i = 0; i < window; i++) {
            const TickInput& in = c.inputs[(size_t)i];
            if (in.presses == 0) continue;
            const bool before = i == 0 ? held : c.inputs[(size_t)i - 1].held;
            if (in.held == before || (!before && (size_t)i + 1 < c.inputs.size() &&
                                      c.inputs[(size_t)i + 1].presses == 0 && !c.inputs[(size_t)i + 1].held))
                taps.push_back(i);
        }
        // A handful of taps is the chunks' and the switches' (they try each
        // one anyway); this is for runs of them.
        if (taps.size() < 8) d.guideDone = true;
        const double scale = std::max(1.0, Bot::get()->updater().getTps() / 240.0);
        const int guideMax = std::min(48, (int)std::lround(16.0 * scale));
        if (!d.guideDone && !d.guideHaveRef) {
            if (!mayWork()) return false;  // more next time
            d.guideRef.clear();
            (void)runFor(d, c.inputs, trimTo, &d.guideRef);
            m_stats.simulations++;
            d.guideHaveRef = true;
        }
        while (!d.guideDone) {
            if (d.guideTries >= guideMax) {
                d.guideDone = true;
                break;
            }
            std::vector<TickInput> variant = c.inputs;
            int presses = 0;
            for (const int i : taps) {
                if (std::find(d.guideKept.begin(), d.guideKept.end(), i) != d.guideKept.end()) continue;
                presses += c.inputs[(size_t)i].presses;
                variant[(size_t)i] = TickInput{0, i == 0 ? held : c.inputs[(size_t)i - 1].held};
            }
            if (presses == 0 || isTabu(d.tick, variant, d.player2)) {
                d.guideDone = true;
                break;
            }
            if (!mayWork()) return false;  // more next time, the same try
            d.guideTries++;
            if (tryTake(variant)) {
                d.trimmed += presses;
                d.guideDone = true;
                break;
            }
            // Where the run first left the script's own path (tryTake left
            // the failed try's samples in scratchTrace): a sample is the
            // state after its input, so the cause is a tap at or before it.
            const auto& ref = d.guideRef;
            const auto& got = d.scratchTrace;
            size_t first = std::min(ref.size(), got.size());
            for (size_t k = 0; k < std::min(ref.size(), got.size()); k++) {
                if (std::fabs(ref[k].x - got[k].x) > 0.01f || std::fabs(ref[k].y - got[k].y) > 0.01f ||
                    ref[k].dead != got[k].dead) {
                    first = k;
                    break;
                }
            }
            int back = -1;
            for (const int i : taps) {
                if ((size_t)i > first) break;
                if (std::find(d.guideKept.begin(), d.guideKept.end(), i) == d.guideKept.end()) back = i;
            }
            if (back < 0) {
                d.guideDone = true;  // nothing taken out explains it: the chunks' turn
                break;
            }
            d.guideKept.push_back(back);
        }
    }

    if (!d.chunkDone) {
        std::vector<int> taps;  // the tick of each tap's press, inside the window
        auto collectTaps = [&]() {
            taps.clear();
            for (int i = 0; i < window; i++) {
                const TickInput& in = c.inputs[(size_t)i];
                if (in.presses == 0) continue;
                const bool before = i == 0 ? held : c.inputs[(size_t)i - 1].held;
                if (in.held == before || (!before && (size_t)i + 1 < c.inputs.size() &&
                                          c.inputs[(size_t)i + 1].presses == 0 && !c.inputs[(size_t)i + 1].held))
                    taps.push_back(i);
            }
        };
        collectTaps();
        if (d.chunkMax <= 0) {
            // 24 tries at 240 TPS. At a higher tick rate the same stretch of
            // play holds more taps (orb spam's unit is two ticks at any rate)
            // and the switch pass's cap stays where it is, so this one grows
            // with the rate - up to that same cap, so the whole trim's cap at
            // most doubles.
            const double scale = std::max(1.0, Bot::get()->updater().getTps() / 240.0);
            d.chunkMax = std::min(96, (int)std::lround(24.0 * scale));
            d.chunkSize = (int)taps.size();  // all of them at once, first
            d.chunkAt = 0;
        }
        for (;;) {
            if (d.chunkAt >= taps.size()) {
                // Every chunk of this size has had its try: halve the size.
                d.chunkSize = (d.chunkSize + 1) / 2;
                d.chunkAt = 0;
            }
            if (d.chunkSize < 2 || taps.size() < 2 || d.chunkTries >= d.chunkMax) {
                d.chunkDone = true;
                break;
            }
            const size_t end = std::min(taps.size(), d.chunkAt + (size_t)d.chunkSize);
            if (end - d.chunkAt < 2) {  // a lone tap left over at the end: the switch pass's
                d.chunkAt = end;
                continue;
            }
            std::vector<TickInput> variant = c.inputs;
            int presses = 0;
            for (size_t k = d.chunkAt; k < end; k++) {
                const int i = taps[k];
                presses += c.inputs[(size_t)i].presses;
                variant[(size_t)i] = TickInput{0, i == 0 ? held : c.inputs[(size_t)i - 1].held};
            }
            // Never what already led nowhere from this tick (see the tabu check below).
            if (isTabu(d.tick, variant, d.player2)) {
                d.chunkAt = end;
                continue;
            }
            if (!mayWork()) return false;  // more next time, from this same chunk
            d.chunkTries++;
            if (tryTake(variant)) {
                d.trimmed += presses;
                collectTaps();  // the taps after it move up: the next chunk starts where this one did
            } else {
                d.chunkAt = end;
            }
        }
    }

    // The ticks inside the window where the input changes.
    std::vector<int> sw;
    auto collect = [&]() {
        sw.clear();
        bool state = held;
        for (int i = 0; i < window; i++) {
            if (c.inputs[(size_t)i].presses > 0 || c.inputs[(size_t)i].held != state) sw.push_back(i);
            state = c.inputs[(size_t)i].held;
        }
    };
    collect();
    if (d.trimMax <= 0) d.trimMax = std::min(96, 8 + 6 * (int)sw.size());

    // What a switch is: a tap that leaves the state as it was (0), a change
    // of state undone by the next switch (1), or one that stays (2).
    auto kindOf = [&](size_t k) {
        const int i = sw[k];
        const bool before = i == 0 ? held : c.inputs[(size_t)i - 1].held;
        if (c.inputs[(size_t)i].held == before) return 0;
        if (k + 1 < sw.size() && c.inputs[(size_t)sw[k + 1]].held == before) return 1;
        return 2;
    };

    while (d.trimAt < sw.size() && d.trimTries < d.trimMax && mayWork()) {
        const int i = sw[d.trimAt];
        const bool before = i == 0 ? held : c.inputs[(size_t)i - 1].held;
        const TickInput at = c.inputs[(size_t)i];
        const int kind = kindOf(d.trimAt);
        const int variants = kind == 2 ? 2 : 1;
        if (d.trimVariant >= variants) {
            d.trimAt++;
            d.trimVariant = 0;
            continue;
        }
        std::vector<TickInput> variant = c.inputs;
        if (kind == 0) {
            // A tap (or a re-press) that leaves the state as it was: drop it.
            variant[(size_t)i] = TickInput{0, before};
        } else if (kind == 1) {
            // A change of state undone by the next switch: flatten the two.
            const int j = sw[d.trimAt + 1];
            for (int t = i; t <= j; t++) variant[(size_t)t] = TickInput{0, before};
        } else if (d.trimVariant == 0) {
            // A change of state that stays: not at all ...
            for (size_t t = (size_t)i; t < variant.size(); t++) variant[t] = TickInput{0, before};
        } else {
            // ... or later (a switch made as soon as the far future looked
            // bad, where a little later would do just as well).
            const int later = i + std::max(2, d.margin / 2);
            if (later >= (int)variant.size()) {
                d.trimVariant++;
                continue;
            }
            for (int t = i; t < later; t++) variant[(size_t)t] = TickInput{0, before};
            variant[(size_t)later] = at;
        }
        // The tabu is checked on an idea as it was generated, and the trim turns many ideas
        // into the same few: a variant that is what already led nowhere from this tick would
        // be played again under another idea's name.
        if (isTabu(d.tick, variant, d.player2)) {
            d.trimVariant++;
            continue;
        }
        d.trimTries++;
        if (tryTake(variant)) {
            d.trimmed++;
            d.trimVariant = 0;
            collect();  // the switch list changed; look at the same place again
        } else {
            d.trimVariant++;
        }
    }
    const bool done = d.trimAt >= sw.size() || d.trimTries >= d.trimMax;
    if (done) {
        if (d.trimmed > 0 && trimTo < H) {
            // The script the trim ends with, over the whole horizon, once: the
            // tries only had to hold up as far as this decision acts, and what
            // is committed is never approved on less than a full run.
            d.scratchTrace.clear();
            const RunResult r = runFor(d, c.inputs, H, &d.scratchTrace);
            m_stats.simulations++;
            m_stats.simulatedTicks += (uint64_t)std::max(0, r.survived);
            if (r.complete || (!d.trimComplete && r.survived >= d.trimFrom)) {
                c.survived = r.survived;
                c.complete = r.complete;
                d.bestTrace.swap(d.scratchTrace);
                d.bestTraceFor = -1;
                d.bestTraceTick = currentTick();
            } else {
                // Fewer clicks, but it does not get as far over the whole
                // horizon: the idea as it was chosen is what is played.
                c.inputs = d.chosenRaw;
                c.survived = d.trimFrom;
                c.complete = d.trimComplete;
                d.trimmed = 0;
                d.bestTraceTick = UINT64_MAX;  // no samples for this script: the commit makes its own
            }
        }
        countEvents(c, held, d.window);
    }
    return done;
}

namespace {
constexpr uint64_t kRunSalt = 0x72756e;           // a plain run
constexpr uint64_t kLateSalt = 0x6c617465;        // robust()'s late run (+ its bar)
constexpr uint64_t kSteerSalt = 0x7374656572;     // a steered idea (+ its look-ahead)
constexpr uint64_t kSearchSalt = 0x736561726368;  // the search (+ its budget and widening)
constexpr uint64_t kOrbSalt = 0x6f726273;         // GucciBot (orbs lane): a run of the backup plan's (evaluateOrbs)

// Two independent 64-bit hashes of (start, ticks, button, salt, script): the
// entries of the script a run of `ticks` reads, and how many there are.
std::pair<uint64_t, uint64_t> memoKey(const Trajectory::SimStart* from, int ticks, bool held,
                                      std::span<const TickInput> in, uint64_t salt) {
    uint64_t a = 1469598103934665603ull, b = 0x9e3779b97f4a7c15ull;
    auto mix = [&](uint64_t v) {
        a = (a ^ v) * 1099511628211ull;
        b = (b ^ v) * 0xff51afd7ed558ccdull;
        b ^= b >> 33;
    };
    mix((uint64_t)(uintptr_t)from);
    mix(salt);
    mix((uint64_t)(uint32_t)ticks);
    mix(held ? 1u : 0u);
    const size_t n = std::min(in.size(), (size_t)std::max(0, ticks));
    mix((uint64_t)n);
    for (size_t i = 0; i < n; i++) mix((uint64_t)in[i].presses * 3u + (in[i].held ? 1u : 0u));
    return {a, b};
}
}  // namespace

// The kept start this decision's runs begin from (a probe's), or nullptr when
// they begin from the live player or from a start carried ahead - those depend
// on where the real game is. Two-player decisions carry the other player's
// script too and are left out.
const Trajectory::SimStart* AbsensePathfinder::memoStart() const {
    if (!m_probe.active || m_decision.pair) return nullptr;
    const Start* st = startAt(m_probe.tick);
    return st && st->sim ? st->sim.get() : nullptr;
}

bool AbsensePathfinder::robust(const Candidate& c, int horizon, bool held, int need, int* lasted) {
    auto* pl = PlayLayer::get();
    if (lasted) *lasted = need;
    if (!pl) return true;
    // No press and no change of state anywhere in it: the script a tick late
    // is the same script, and it was already run over this horizon.
    if (c.events == 0 && c.evaluated && !c.inputs.empty()) {
        if (lasted) *lasted = c.complete ? need : std::min(c.survived, need);
        return c.complete || c.survived >= need;
    }
    std::vector<TickInput> late;
    late.reserve(c.inputs.size());
    late.push_back({0, held});
    for (size_t i = 0; i + 1 < c.inputs.size(); i++) late.push_back(c.inputs[i]);
    const Trajectory::SimStart* lateFrom = memoStart();
    const auto lateKey = lateFrom ? memoKey(lateFrom, horizon, m_decision.held, late, kLateSalt + ((uint64_t)(uint32_t)need << 32))
                                  : std::pair<uint64_t, uint64_t>{0, 0};
    if (lateFrom) {
        const auto it = m_runMemo.find(lateKey.first);
        if (it != m_runMemo.end() && it->second.check == lateKey.second) {
            if (lasted) *lasted = it->second.complete ? need : std::min(it->second.survived, need);
            return it->second.complete || it->second.survived >= need;
        }
    }
    // Only whether it lasts `need` ticks is asked: a run of min(horizon, need)
    // ticks gives the same answer (it is a prefix of the longer one).
    const RunResult r = runFor(m_decision, late, std::min(horizon, std::max(1, need)));
    m_stats.simulations++;
    m_stats.simulatedTicks += (uint64_t)std::max(0, r.survived);
    if (lateFrom) {
        if (m_runMemo.size() >= kMaxRunMemo) m_runMemo.clear();
        RunMemo& m = m_runMemo[lateKey.first];
        m = RunMemo{};
        m.check = lateKey.second;
        m.survived = r.survived;
        m.complete = r.complete;
    }
    if (lasted) *lasted = r.complete ? need : std::min(r.survived, need);
    return r.complete || r.survived >= need;
}

bool AbsensePathfinder::evaluate(Candidate& c, int horizon, bool held, std::vector<TraceSample>* trace) {
    if (c.evaluated) return true;
    auto* pl = PlayLayer::get();
    if (!pl) return false;
    // From a kept start, what an earlier pass or retry already ran there is looked
    // up instead of run again (see memoStart) - the steering as well.
    const Trajectory::SimStart* from = memoStart();
    // (A route idea's way to its gate is part of the steer: a different run,
    // a different memo.)
    const auto steerKey = from && c.steer > 0
                              ? memoKey(from, horizon, held, c.prefix, kSteerSalt + (uint64_t)(uint32_t)c.steer)
                              : std::pair<uint64_t, uint64_t>{0, 0};
    if (from && c.steer > 0 && c.inputs.empty()) {
        const auto it = m_runMemo.find(steerKey.first);
        if (it != m_runMemo.end() && it->second.check == steerKey.second) {
            if (it->second.script.empty()) {
                c.evaluated = true;
                c.survived = -1;
                return true;
            }
            c.inputs = it->second.script;
            const TickInput last = c.inputs.back();
            while ((int)c.inputs.size() < horizon) c.inputs.push_back({0, last.held});
            countEvents(c, held, m_decision.window);
            c.claimed = it->second.claimed;
        }
    }
    if (c.steer > 0 && c.inputs.empty()) {
        // The steering itself, then its script is judged like any other.
        const Decision& d = m_decision;
        std::vector<uint8_t> played;  // the button on the ticks before, for the click rules (as far as they look)
        if (m_clicks.on()) {
            const auto& history = d.pair && d.player2 ? m_history2 : m_history;
            const size_t n = playedBefore(d);
            for (size_t i = n - std::min(n, (size_t)std::max(m_clicks.second, m_clicks.least) + 1); i < n; i++)
                played.push_back(history[i].held ? 1 : 0);
        }
        const RunResult sr = d.pair ? Bot::get()->trajectory().steer(pl, !d.player2, horizon, held, c.steer, c.inputs,
                                                                     d.other, d.otherHeld, c.prefix, &m_clicks, played)
                                    : Bot::get()->trajectory().steer(pl, true, horizon, held, c.steer, c.inputs, {},
                                                                     false, c.prefix, &m_clicks, played);
        m_stats.simulations++;
        m_stats.simulatedTicks += (uint64_t)std::max(0, sr.simulated);
        if (from) {
            if (m_runMemo.size() >= kMaxRunMemo) m_runMemo.clear();
            RunMemo& m = m_runMemo[steerKey.first];
            m = RunMemo{};
            m.check = steerKey.second;
            m.script = c.inputs;
            m.claimed = sr.complete ? horizon : sr.survived;
        }
        if (c.inputs.empty()) {
            // Nothing could be steered at all (the state is already lost):
            // this is not an idea. It used to count as one that "lasts 0",
            // win the tie on fewest clicks when everything dies at once, and
            // be committed as a plan with nothing in it - which plays
            // nothing, so the same decision ran again a hundred times a
            // second at the same tick, forever.
            c.evaluated = true;
            c.survived = -1;
            return true;
        }
        const TickInput last = c.inputs.back();
        while ((int)c.inputs.size() < horizon) c.inputs.push_back({0, last.held});
        countEvents(c, held, m_decision.window);
        c.claimed = sr.complete ? horizon : sr.survived;
    }
    // GucciBot (2026-11-19, orbs lane): the stuck rule's backup plan judges
    // the script with orb clicks tried (off: never, and nothing below changes).
    if (m_orbBackup) return evaluateOrbs(c, horizon, held, trace, from);
    if (m_clicks.on() && !c.inputs.empty()) {
        // Clicking like a person: the idea as a finger can play it. (What the
        // steering said of its own script doesn't count for this one.)
        byHand(c, held);
        countEvents(c, held, m_decision.window);
        if (c.steer > 0) c.claimed = -1;
    }
    const auto runKey = from ? memoKey(from, horizon, held, c.inputs, kRunSalt) : std::pair<uint64_t, uint64_t>{0, 0};
    if (from) {
        const auto it = m_runMemo.find(runKey.first);
        if (it != m_runMemo.end() && it->second.check == runKey.second) {
            const RunMemo& m = it->second;
            c.survived = m.survived;
            c.complete = m.complete;
            c.reach = reachOf(m.x, m.goingLeft);
            c.evaluated = true;
            // The simulation is right about where it stands: nothing in the
            // level can move it, or everything that can is a kind the World
            // runs for this run (world::certaintyOf).
            c.killerStatic = m.died && m.killer.valid &&
                             ((m.killer.id != 0 && m.killer.certainty != Trajectory::Killer::Certainty::Uncertain) ||
                              m.killer.voidDeath);
            c.killerId = m.killer.valid ? m.killer.id : 0;
            c.killerUid = m.killer.valid ? m.killer.uid : 0;
            c.killerX = m.killer.x;
            c.killerY = m.killer.y;
            return true;
        }
    }
    // GucciBot (2026-11-15, the vsearch lane): "Show the search" records this
    // run's path while it is on (PathTap: read only, see search_view.hpp).
    PathTap* const tap =
        absense::view::tapFor((uint64_t)m_decision.began.time_since_epoch().count());
    if (tap) Bot::get()->trajectory().setPathTap(tap);
    const RunResult r = runFor(m_decision, c.inputs, horizon, trace);
    if (tap) {
        Bot::get()->trajectory().setPathTap(nullptr);
        const auto& all = m_decision.candidates;
        const bool mine = !all.empty() && &c >= all.data() && &c < all.data() + all.size();
        absense::view::keep(mine ? (int)(&c - all.data()) : -1, r.survived, r.complete);
    }
    m_stats.simulations++;
    m_stats.simulatedTicks += (uint64_t)std::max(0, r.survived) + (r.died ? 1u : 0u);
    c.survived = r.survived;
    c.complete = r.complete;
    c.reach = reachOf(r.x, r.goingLeft);
    c.evaluated = true;
    {
        const auto& k = Bot::get()->trajectory().lastKiller();
        // A fall out of the top of the level is as certain as a static spike
        // (Trajectory::inVoid): going back from it, not playing into it - the
        // game only kills the player seconds later, and a repair started from
        // there would sit past the gap that caused it.
        c.killerStatic = r.died && k.valid &&
                         ((k.id != 0 && k.certainty != Trajectory::Killer::Certainty::Uncertain) || k.voidDeath);
        c.killerId = k.valid ? k.id : 0;
        c.killerUid = k.valid ? k.uid : 0;
        c.killerX = k.x;
        c.killerY = k.y;
        if (from) {
            if (m_runMemo.size() >= kMaxRunMemo) m_runMemo.clear();
            RunMemo& m = m_runMemo[runKey.first];
            m = RunMemo{};
            m.check = runKey.second;
            m.survived = r.survived;
            m.complete = r.complete;
            m.died = r.died;
            m.x = r.x;
            m.goingLeft = r.goingLeft;
            m.killer = k;
        }
    }
    if (c.claimed >= 0 && std::abs(c.claimed - (r.complete ? horizon : r.survived)) > 1) {
        m_stats.unrepeatable++;
        // The steering and a plain run of its script disagree: the
        // simulation's branch-and-restore is not putting something back.
        log("%s says it lasts %d ticks but its script lasts %d", c.name.c_str(), c.claimed, r.survived);
    }
    return true;
}

// GucciBot (2026-11-19, orbs lane): evaluate() while the stuck rule's backup
// plan is on (see kOrbContacts and engageOrbBackup). The idea's script is run
// as it is, with its samples. Where they show the copy on an orb it has not
// fired after a tick (TraceSample::onRing) and the script presses nothing on
// the next tick, the script is run again with a click on that tick - a few
// ticks of the contact, spread over it, since a gravity orb flips the copy
// somewhere else at each - and the version that lasts longest is kept if it
// lasts longer than the one before it. Then the same for the next orb the
// kept version touches, a few orbs at most: a chain, so a jump that sets the
// orbs up is credited with where they take the copy. A click is a press held
// for its tick: from a held button a release and a press inside the tick (the
// hold goes on), from a free one a press that the idea's own next tick lets go
// of. What is kept becomes the idea's inputs, so committing the idea commits
// its clicks (the trim may still take one out where the path does as well
// without it). A route idea's way to its gate stays as its leg found it: the
// clicks go after it. Everything a plain evaluate() fills in comes from the
// version kept, the samples too, so the verdict, the commit and the drift
// check all see what is played. The idea's own script goes in orbRaw (the
// whole-horizon copy of a screened idea starts again from it), the clicks'
// ticks in orbAt, and its first event stays its own (decide's shortcut and the
// Rest stage's keepSame compare it with keep's). From a kept start the answer
// goes in the run memo under a salt of its own, so a run made without clicks
// is never taken for one made with them, or the other way round.
bool AbsensePathfinder::evaluateOrbs(Candidate& c, int horizon, bool held, std::vector<TraceSample>* trace,
                                     const Trajectory::SimStart* from) {
    auto* pl = PlayLayer::get();
    if (!pl) return false;
    Decision& d = m_decision;
    const int ownFirst = c.firstEvent;
    auto fillKiller = [&c](bool died, const Trajectory::Killer& k) {
        c.killerStatic = died && k.valid &&
                         ((k.id != 0 && k.certainty != Trajectory::Killer::Certainty::Uncertain) || k.voidDeath);
        c.killerId = k.valid ? k.id : 0;
        c.killerUid = k.valid ? k.uid : 0;
        c.killerX = k.x;
        c.killerY = k.y;
    };
    const auto key = from ? memoKey(from, horizon, held, c.inputs, kOrbSalt) : std::pair<uint64_t, uint64_t>{0, 0};
    if (from) {
        const auto it = m_runMemo.find(key.first);
        if (it != m_runMemo.end() && it->second.check == key.second) {
            const RunMemo& m = it->second;
            if (!m.orbAt.empty() && !m.script.empty()) {
                c.orbRaw = c.inputs;
                c.inputs = m.script;
                c.orbAt = m.orbAt;
                c.orbFrom = m.orbFrom;
                countEvents(c, held, d.window);
                c.firstEvent = ownFirst;
            }
            c.survived = m.survived;
            c.complete = m.complete;
            c.reach = reachOf(m.x, m.goingLeft);
            c.evaluated = true;
            fillKiller(m.died, m.killer);
            return true;
        }
    }

    // The script as it is (its path is the one "Show the search" draws).
    std::vector<TraceSample> samples;
    PathTap* const tap = absense::view::tapFor((uint64_t)d.began.time_since_epoch().count());
    if (tap) Bot::get()->trajectory().setPathTap(tap);
    RunResult r = runFor(d, c.inputs, horizon, &samples);
    if (tap) {
        Bot::get()->trajectory().setPathTap(nullptr);
        const auto& all = d.candidates;
        const bool mine = !all.empty() && &c >= all.data() && &c < all.data() + all.size();
        absense::view::keep(mine ? (int)(&c - all.data()) : -1, r.survived, r.complete);
    }
    m_stats.simulations++;
    m_stats.simulatedTicks += (uint64_t)std::max(0, r.survived) + (r.died ? 1u : 0u);
    Trajectory::Killer killer = Bot::get()->trajectory().lastKiller();
    if (c.claimed >= 0 && std::abs(c.claimed - (r.complete ? horizon : r.survived)) > 1) {
        m_stats.unrepeatable++;
        log("%s says it lasts %d ticks but its script lasts %d", c.name.c_str(), c.claimed, r.survived);
    }

    // The clicks.
    const int plainLasted = r.survived;
    const int maxContacts = c.screen ? kOrbScreenContacts : kOrbContacts;
    const int maxTries = c.screen ? kOrbScreenTries : kOrbTries;
    const int maxRuns = c.screen ? kOrbScreenRuns : kOrbIdeaRuns;
    std::vector<TickInput> inputs = c.inputs;
    // A run repeats a script's last entry past its end: a click there would be
    // repeated on every tick after it, so a short script is padded out with
    // that same entry first (its own run reads the same).
    if (!inputs.empty())
        while ((int)inputs.size() < horizon) inputs.push_back(inputs.back());
    std::vector<int> at;
    int runs = 0;
    int contacts = 0;
    int firstClick = std::max(1, c.gateTicks);  // the first input a click may go on (a sample before it shows the orb)
    auto lasts = [](const RunResult& x) -> int64_t { return x.complete ? INT64_MAX : (int64_t)x.survived; };
    while (contacts < maxContacts && runs < maxRuns && !r.complete && r.survived < horizon &&
           d.orbRuns < kOrbDecisionRuns) {
        // The last input a click can go on: the one of the tick the copy dies in.
        const int lastIn = std::min({r.survived, horizon - 1, (int)inputs.size() - 1});
        int a = -1;
        for (int i = firstClick - 1; i >= 0 && i < (int)samples.size() && i + 1 <= lastIn; i++) {
            if (samples[(size_t)i].onRing && inputs[(size_t)i + 1].presses == 0) {
                a = i;
                break;
            }
        }
        if (a < 0) break;
        int b = a;  // the contact: samples a..b on the orb, so a click on a + 1 .. b + 1 fires it
        while (b + 1 < (int)samples.size() && b + 2 <= lastIn && samples[(size_t)b + 1].onRing) b++;
        contacts++;
        const int j0 = a + 1, j1 = b + 1;
        int ticks[kOrbTries] = {};
        int n = 0;
        auto add = [&](int j) {
            if (j < j0 || j > j1 || n >= kOrbTries || inputs[(size_t)j].presses != 0) return;
            for (int k = 0; k < n; k++)
                if (ticks[k] == j) return;
            ticks[n++] = j;
        };
        // Inside the contact first: on a tie the earlier try is kept, and a
        // click at either end is the one a tick late (the slack check) misses.
        const double span = (double)(j1 - j0);
        if (maxTries >= 4) {
            add(j0 + (int)std::lround(span / 3.0));
            add(j0 + (int)std::lround(span * 2.0 / 3.0));
        } else {
            add(j0 + (int)std::lround(span / 2.0));
        }
        add(j0);
        add(j1);
        bool found = false;
        int bestJ = -1;
        std::vector<TickInput> bestIn;
        RunResult bestR;
        Trajectory::Killer bestK;
        std::vector<TraceSample> bestS;
        for (int k = 0; k < n && k < maxTries && runs < maxRuns; k++) {
            if (d.orbRuns >= kOrbDecisionRuns) break;
            const int j = ticks[k];
            std::vector<TickInput> v = inputs;
            v[(size_t)j] = TickInput{1, true};
            std::vector<TraceSample> vs;
            const RunResult vr = runFor(d, v, horizon, &vs);
            runs++;
            d.orbRuns++;
            const uint64_t ran = (uint64_t)std::max(0, vr.survived) + (vr.died ? 1u : 0u);
            m_stats.simulations++;
            m_stats.simulatedTicks += ran;
            m_stats.orbRuns++;
            m_stats.orbTicks += ran;
            if (lasts(vr) > lasts(found ? bestR : r)) {
                found = true;
                bestJ = j;
                bestIn = std::move(v);
                bestR = vr;
                bestK = Bot::get()->trajectory().lastKiller();
                bestS = std::move(vs);
            }
        }
        if (d.orbRuns >= kOrbDecisionRuns && !d.orbCapped) {
            d.orbCapped = true;
            if (++m_stats.orbCapped <= 20)
                log("tick %llu: backup plan: this decision's %d extra runs for orb clicks are spent; its other ideas "
                    "are judged without them",
                    (unsigned long long)d.tick, kOrbDecisionRuns);
        }
        if (found) {
            inputs = std::move(bestIn);
            r = bestR;
            killer = bestK;
            samples = std::move(bestS);
            at.push_back(bestJ);
            firstClick = bestJ + 1;
        } else {
            firstClick = b + 2;  // no click on this orb helped: the next one the same version touches
        }
    }
    if (runs > 0) m_stats.orbIdeas++;
    if (!at.empty()) {
        m_stats.orbKept++;
        c.orbRaw = std::move(c.inputs);
        c.inputs = std::move(inputs);
        c.orbAt = at;
        c.orbFrom = plainLasted;
        countEvents(c, held, d.window);
        c.firstEvent = ownFirst;
    }
    c.survived = r.survived;
    c.complete = r.complete;
    c.reach = reachOf(r.x, r.goingLeft);
    c.evaluated = true;
    fillKiller(r.died, killer);
    if (from) {
        if (m_runMemo.size() >= kMaxRunMemo) m_runMemo.clear();
        RunMemo& m = m_runMemo[key.first];
        m = RunMemo{};
        m.check = key.second;
        m.survived = r.survived;
        m.complete = r.complete;
        m.died = r.died;
        m.x = r.x;
        m.goingLeft = r.goingLeft;
        m.killer = killer;
        if (!at.empty()) {
            m.script = c.inputs;
            m.orbAt = at;
            m.orbFrom = plainLasted;
        }
    }
    if (trace) *trace = std::move(samples);
    return true;
}

// A decision is made in slices (one per call, the frame loop calls again
// while it has time): the cheap ideas are judged a few at a time, and only
// when none of them lasts the whole horizon does the branching search run,
// also in slices, so the game keeps drawing whatever the search costs.
// GucciBot (docs/ROUTE_ENGINE_PLAN.md step 3): the calm gap, the shortest
// time between two input changes a route leg may use before it counts as fast
// clicking: 33 ms, about 15 clicks a second at most, until Nigel picks his
// number. A leg goes below it only where nothing calmer gets through.
int AbsensePathfinder::calmTicks() const {
    const double tps = Bot::get()->updater().getTps();
    return std::max(1, (int)std::lround(kCalmSeconds * tps));
}

// The counts every leg search gets (step R4's, the route drive's), and why one
// could not run; true when it found a way.
bool AbsensePathfinder::countLeg(Decision& d, const Trajectory::Leg& leg) {
    if (leg.error) {
        m_stats.routeErrors++;
        const bool clock = std::string_view(leg.error).find("time safety") != std::string_view::npos;
        if (clock) m_stats.legSafety++;
        // Why (step 1d): the first time each reason comes up in a
        // run, and every 50th after that.
        if (m_routeWhy != leg.error) {
            m_routeWhy = leg.error;
            m_routeWhyCount = 0;
        }
        if (m_routeWhyCount++ % 50 == 0)
            log("tick %llu: no route search here: %s (%llu steps, %.0f ms)", (unsigned long long)d.tick,
                leg.error, (unsigned long long)leg.steps, leg.ms);
        return false;
    }
    m_stats.routeLegs++;
    m_stats.routeTicks += (uint64_t)leg.ticks;
    m_stats.routeMs += leg.ms;
    const bool found = leg.outcome == Trajectory::Leg::Outcome::Found && !leg.witness.empty();
    if (found) m_stats.routeFound++;
    else (leg.outcome == Trajectory::Leg::Outcome::OutOfBudget ? m_stats.routeBudget : m_stats.routeNone)++;
    return found;
}

// What a route leg search came back with: its ways in as ideas, or why there
// were none (step R4's handling, lifted out of decide() when the search was
// sliced in step 3).
void AbsensePathfinder::takeRouteLeg(Decision& d, const Trajectory::Leg& leg) {
    const double tps = Bot::get()->updater().getTps();
    const bool found = countLeg(d, leg);
    if (!leg.error) {
        // A gate whose gap keeps failing gets priced up and the route planned again.
        absense::route::noteLeg(leg.gateX, leg.gateLo, found);
        if (found) {
            // The way in with the most room, then up to two others
            // through the same gate, so the verdict's late-input
            // check has more than one of the route's ways to pick from.
            // Each is steered on past the gate (a steer 16 that
            // starts with the way as its script): held there
            // instead, the idea was judged on whatever the held
            // button ran into next, not on the route.
            std::vector<const std::vector<TickInput>*> ways{&leg.witness};
            for (auto const& w : leg.alternates) ways.push_back(&w);
            const int lookahead = std::max(1, (int)std::lround(16.0 * std::max(1.0, tps / 240.0)));
            for (size_t k = 0; k < ways.size(); k++) {
                const std::vector<TickInput>& way = *ways[k];
                if (way.empty() || (int)way.size() > d.H) continue;
                Candidate c;
                char name[64];
                if (k == 0) std::snprintf(name, sizeof(name), "route to x %.0f", leg.gateX);
                else std::snprintf(name, sizeof(name), "route to x %.0f #%zu", leg.gateX, k + 1);
                c.name = name;
                c.steer = lookahead;
                c.prefix = way;
                c.gateTicks = (int)way.size();
                d.candidates.push_back(std::move(c));
                d.routeIdeas = true;
                d.routeGateX = leg.gateX;
            }
        }
    }
}

// The ideas after the route's: the steered ones, then the rest, with the kinds
// that usually win here first.
void AbsensePathfinder::finishIdeas(Decision& d) {
    const bool learning = SLSettings::get()->pathfinder.learn && absense::memory::Store::get().isOpen();
    buildSteeredCandidates(d.candidates, d.held, d.H);
    d.steersEnd = d.candidates.size();
    buildCandidates(d.candidates, d.held, d.H);
    if (learning && d.candidates.size() > d.steersEnd) {
        // The kinds of idea that usually win in this situation go first
        // (scored once each: a score builds a string and walks two maps,
        // and a comparison sort asked for two of them per comparison).
        auto& mem = absense::memory::Store::get();
        const size_t n = d.candidates.size() - d.steersEnd;
        std::vector<std::pair<uint32_t, size_t>> order(n);
        for (size_t i = 0; i < n; i++) order[i] = {mem.score(d.situation, d.candidates[d.steersEnd + i].name), i};
        std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::vector<Candidate> sorted;
        sorted.reserve(n);
        for (const auto& [score, i] : order) sorted.push_back(std::move(d.candidates[d.steersEnd + i]));
        std::move(sorted.begin(), sorted.end(), d.candidates.begin() + (std::ptrdiff_t)d.steersEnd);
    }
    for (size_t i = d.steersEnd; i < d.candidates.size(); i++) {
        if (d.candidates[i].name == "keep") {
            d.keep = (int)i;
            break;
        }
    }
    d.stage = Decision::Steers;
}

// ---- Rescue legs (GucciBot, 2026-10-23)

// A dead end that keeps coming back to one spot is repaired from the stops
// before it, so the way past has to come from one of them. What a stop tries -
// steers, taps and releases, the played path with an input moved, random ideas,
// the branching search - are shapes tried one at a time, not a search for the
// way, and a narrow way is easily none of them. On The Nightmare (online 13519,
// the normal engine) every repair died at object 61 at (21345, 94) in a ball
// corridor, 224 dead ends in five minutes, while the leg search
// (gucci_route_leg, any height) from the saved path's state at tick 16050 found
// a way to x 21500 in half a second; from tick 16200 there was none. So once a
// spot has beaten a repair - two dead ends there, or widened - every stop's
// decision of its repairs also runs a leg search from the stop's own state to a
// gate two blocks past the dead end, at any height. Not with Route drives (its
// decisions are legs already), not for two players with separate controls, and
// not where a leg cannot go: a platformer, or a player going left or already
// past the gate (legs go rightwards to a gate ahead of where they begin).
bool AbsensePathfinder::rescueWanted(Decision& d) {
    if (!m_repair.active || d.pair || absense::route::drivesEnabled()) return false;
    auto* pl = PlayLayer::get();
    if (!pl || pl->m_isPlatformer || d.tick >= m_repair.deathTick) return false;
    const double tps = Bot::get()->updater().getTps();
    const Trap* trap = trapAt(m_repair.deathTick, (uint64_t)std::lround(32.0 * std::max(1.0, tps / 240.0)));
    if (!trap || (trap->fails < 2 && trap->level == 0)) return false;
    // Further past the death each time the spot beats the repair again, up to
    // five times as far: in The Nightmare's 75% ball corridor the rescue legs
    // found ways two blocks past the death at once, and each died just after
    // (2026-10-23 -hh: the next spikes between x 21375 and 21416, 220 dead
    // ends) - the way that does get through, found by hand, was some five
    // blocks long.
    const int further = std::min(4, std::max(trap->fails - 2, trap->level));
    d.rescueX = m_repair.deathX + kRescuePast * (float)(1 + further);
    const Trajectory::StartState st = decisionState(d);
    return !st.goingLeft && st.x < d.rescueX;
}

// The rescue leg itself, from the decision's own state (a stop's kept start)
// to x rescueX at any height, in slices like the route's legs (the Route
// stage). Its budget is simulated steps - a drive leg's, and up to four times
// that at a widened spot, as the search's grows there - so a stop gives the same
// answer on every run; the clock is only a safety stop. No calm gap: a leg that
// prefers one falls back to none only once everything has died with it, each
// try starting over inside the same steps, and the way a rescue is for is the
// one the calm ideas keep missing (its ways are still ranked fewest changes
// first). False when it could not begin; the line says why.
bool AbsensePathfinder::beginRescueLeg(Decision& d) {
    d.rescue = false;  // one try a decision
    auto* pl = PlayLayer::get();
    auto* traj = Bot::get()->trajectory().unsafeInner();
    Trajectory::Leg refused;
    if (pl && traj) {
        const double tps = Bot::get()->updater().getTps();
        const int widened = 1 + std::min(d.level, 3);
        Trajectory::LegGoal goal;
        goal.inDecision = true;
        goal.held = d.held;
        goal.x = d.rescueX;
        goal.lo = 1.0f;  // lo > hi: any height, as gucci_route_leg asks for it
        goal.hi = 0.0f;
        goal.maxTicks = d.H;
        goal.frontierCap = 128;
        goal.maxSteps = (int)std::lround(kDriveLegSteps * std::max(1.0, tps / 240.0) * widened);
        goal.maxMs = kDriveLegSafetyMs * widened;
        goal.dotsEvery = 0;
        goal.witnesses = 3;
        goal.calmTicks = 0;
        goal.cellY = kLegCellY;  // a UFO's or swing's phases keep a share of the cap
        if (traj->beginLeg(pl, goal, refused)) {
            d.rescueLeg = true;
            return true;
        }
    } else {
        refused.error = "the simulation is not there";
    }
    takeRescueLeg(d, refused);
    return false;
}

// GucciBot (2026-10-24): what a leg search's states came to, for the rescue
// and drive leg lines (docs/AI_KNOWS_THE_GAME_PLAN.md step 0): the most live
// states it carried on one tick, whether any were dropped for room (the cap:
// an empty end is then no proof), and how often its calm gap was relaxed. A
// UFO leg stuck at 2 live states is a leg that cannot fly. GucciBot
// (BLOODBATH2.md): and, when the cap was shared, between how many classes at
// most (gravity, kind, size, the goal object, a flying copy's height cell).
static std::string legStats(const Trajectory::Leg& leg) {
    return fmt::format("peak {} live state{}, {}{}, calm gap relaxed {} time{}", leg.peakFrontier,
                       leg.peakFrontier == 1 ? "" : "s",
                       leg.peakClasses > 1 ? fmt::format("{} classes kept apart, ", leg.peakClasses) : std::string(),
                       leg.capped ? "some dropped for room" : "none dropped for room", leg.relaxed,
                       leg.relaxed == 1 ? "" : "s");
}

// What a rescue leg came back with: each way in an idea of its own - the way,
// then a steer 16 on past the gate, as a route idea is made - put in front of
// every other idea, so they are judged first. Nothing else about them is
// special: no gate of the route's (better() gives them no place ahead), the
// decision's own bar, the slack check and the trim as for any idea. One line
// either way.
void AbsensePathfinder::takeRescueLeg(Decision& d, const Trajectory::Leg& leg) {
    const unsigned long long tick = (unsigned long long)d.tick;
    const unsigned long long before = (unsigned long long)(m_repair.deathTick > d.tick ? m_repair.deathTick - d.tick : 0);
    if (leg.error) {
        log("tick %llu: rescue leg to x %.0f (%llu before the dead end) could not run: %s (%llu steps)", tick, d.rescueX,
            before, leg.error, (unsigned long long)leg.steps);
        return;
    }
    const std::string stats = legStats(leg);
    if (leg.outcome != Trajectory::Leg::Outcome::Found || leg.witness.empty()) {
        // GucciBot (BLOODBATH2.md, ANOMALIES item 1 fix 3): "out of room or
        // steps" was two endings - everything died after the cap had dropped
        // some (the dropped might have got there), or the steps or the
        // horizon ran out with states still alive.
        const char* why = leg.outcome == Trajectory::Leg::Outcome::Impossible ? "impossible"
                          : leg.outcome == Trajectory::Leg::Outcome::NotFound ? "nothing alive gets there"
                          : leg.emptied ? "everything died; some had been dropped for room"
                                        : "out of steps or ticks";
        log("tick %llu: rescue leg to x %.0f (%llu before the dead end): not found (%s) after %d ticks, %llu steps, "
            "%.0f ms; %s",
            tick, d.rescueX, before, why, leg.ticks, (unsigned long long)leg.steps, leg.ms, stats.c_str());
        return;
    }
    const double tps = Bot::get()->updater().getTps();
    const int lookahead = std::max(1, (int)std::lround(16.0 * std::max(1.0, tps / 240.0)));
    std::vector<const std::vector<TickInput>*> ways{&leg.witness};
    for (auto const& w : leg.alternates) ways.push_back(&w);
    std::vector<Candidate> rescue;
    for (size_t k = 0; k < ways.size(); k++) {
        const std::vector<TickInput>& way = *ways[k];
        if (way.empty() || (int)way.size() > d.H) continue;
        Candidate c;
        c.name = k == 0 ? fmt::format("rescue leg to x {:.0f}", d.rescueX)
                        : fmt::format("rescue leg to x {:.0f} #{}", d.rescueX, k + 1);
        c.steer = lookahead;
        c.prefix = way;
        rescue.push_back(std::move(c));
    }
    log("tick %llu: rescue leg to x %.0f (%llu before the dead end): found %zu way%s in after %d ticks, %llu steps, "
        "%.0f ms; %s; tried first",
        tick, d.rescueX, before, rescue.size(), rescue.size() == 1 ? "" : "s", leg.ticks, (unsigned long long)leg.steps,
        leg.ms, stats.c_str());
    // In front of the rest. Nothing points into the list yet - no idea has
    // been judged, and the marks of the stages after this one are set later.
    d.candidates.insert(d.candidates.begin(), std::make_move_iterator(rescue.begin()),
                        std::make_move_iterator(rescue.end()));
}

// ---- Route drives (docs/ROUTE_ENGINE_PLAN.md step 5)

// How far a drive's idea must live to get through: `clear` ticks past its gate
// with the steering carrying on - the cheap form of the two-leg rule: what
// comes right after the gate must not be certain death - and, while a repair's
// spot is ahead, past that spot as well. Within the decision's horizon.
int AbsensePathfinder::driveBar(const Decision& d, const Candidate& c) const {
    return std::min(d.H, std::max(c.gateTicks + d.clear, d.driveNeed));
}

// Every way a leg finds crosses the gate's x inside its option's band with the
// object fired or not as asked (the leg's own test); the idea gets through
// when it also lives as far as driveBar says, or finishes the level.
bool AbsensePathfinder::drivePasses(const Decision& d, const Candidate& c) const {
    return c.driveOption >= 0 && c.gateTicks > 0 && c.evaluated && !c.inputs.empty() &&
           (c.complete || c.survived >= driveBar(d, c));
}

// The leg of the next option that can begin one: from the decision's own state
// (its kept start, or the end of the plan playing when it is decided ahead),
// into the option's band at the gate's x, with its object fired or not as the
// option asks. False when no option is left.
bool AbsensePathfinder::beginDriveLeg(Decision& d) {
    auto* pl = PlayLayer::get();
    auto* traj = Bot::get()->trajectory().unsafeInner();
    if (!pl || !traj) return false;
    const double tps = Bot::get()->updater().getTps();
    for (; d.driveAt < d.driveOptions.size(); d.driveAt++) {
        Decision::DriveOption& o = d.driveOptions[d.driveAt];
        Trajectory::LegGoal goal;
        goal.inDecision = true;
        goal.held = d.held;
        goal.maxTicks = d.H;
        goal.frontierCap = 128;
        goal.maxSteps = (int)std::lround(kDriveLegSteps * std::max(1.0, tps / 240.0));
        goal.maxMs = kDriveLegSafetyMs;
        // GucciBot (2026-11-16, pf3 lane; pf_fork_dual): the drive into a
        // mode portal stacked on a dual portal gets twice the steps and a
        // clock that doesn't bind first. On GRIEF (a heavy level, on a busy
        // PC) the leg from a second before the hidden cube portal stopped on
        // its 6 s safety after 10368 of its 60000 steps, so the jump went back
        // and never tried the portal. A fork jump happens a few times a run at
        // most, and with the steps deciding, the answer is the same on every PC.
        if (d.forkForce && m_forkForced.gate.onDual) {
            goal.maxSteps *= 2;
            goal.maxMs = kDriveLegSafetyMs * kForkDualLegClock;
        }
        goal.dotsEvery = 0;
        goal.witnesses = 3;
        goal.calmTicks = calmTicks();
        // The gate itself, by its x and the option's band - not as `gates`,
        // which skip a gate less than a column ahead of where the run begins:
        // the next gate can be that close (nextChoices takes the first column
        // of gates past the one the decision is in).
        goal.x = o.x;
        goal.lo = o.lo;
        goal.hi = o.hi;
        if (o.uid != 0 && (o.mustFire || o.mustNotFire)) {
            GameObject* found = absense::route::objectOf(pl, o.uid);
            auto* object = found ? geode::cast::typeinfo_cast<EnhancedGameObject*>(found) : nullptr;
            if (!object) {
                // A use or a skip the leg cannot check is no use or skip: the
                // band alone could be crossed either way.
                o.result = "its object is not in the level";
                continue;
            }
            if (o.mustFire) goal.fireObject = object;
            else goal.avoidObject = object;
        }
        Trajectory::Leg refused;
        if (traj->beginLeg(pl, goal, refused)) return true;
        (void)countLeg(d, refused);
        o.result = fmt::format("could not run ({})", refused.error ? refused.error : "no reason given");
    }
    return false;
}

// What a drive's leg came back with: each way it found into the option's band
// an idea of its own - the way, then a steer 16 on past the gate, as step R4's
// route ideas - or why there was none.
void AbsensePathfinder::takeDriveLeg(Decision& d, const Trajectory::Leg& leg) {
    if (d.driveAt >= d.driveOptions.size()) return;
    Decision::DriveOption& o = d.driveOptions[d.driveAt];
    const bool found = countLeg(d, leg);
    if (leg.error) {
        o.result = fmt::format("could not run ({})", leg.error);
        return;
    }
    o.legStats = legStats(leg);
    // A gap nothing gets into with nothing asked of the way (FREE) is priced
    // up, and the next ranking tries elsewhere first. Only FREE: a use or a
    // skip that fails says nothing about the gap around it.
    if (o.free) absense::route::noteLeg(o.x, o.gapLo, found);
    if (!found) {
        o.result = leg.outcome == Trajectory::Leg::Outcome::OutOfBudget
                       ? (leg.emptied ? fmt::format("everything died after {} ticks, some dropped for room", leg.ticks)
                                      : fmt::format("out of steps or ticks after {} ticks", leg.ticks))
                   : leg.outcome == Trajectory::Leg::Outcome::Impossible ? std::string("impossible")
                                                                         : std::string("no way in");
        return;
    }
    const double tps = Bot::get()->updater().getTps();
    const int lookahead = std::max(1, (int)std::lround(16.0 * std::max(1.0, tps / 240.0)));
    std::vector<const std::vector<TickInput>*> ways{&leg.witness};
    for (auto const& w : leg.alternates) ways.push_back(&w);
    int added = 0;
    for (size_t k = 0; k < ways.size(); k++) {
        const std::vector<TickInput>& way = *ways[k];
        if (way.empty() || (int)way.size() > d.H) continue;
        Candidate c;
        c.name = k == 0 ? fmt::format("route: {} at x {:.0f}", o.label, o.x)
                        : fmt::format("route: {} at x {:.0f} #{}", o.label, o.x, k + 1);
        c.steer = lookahead;
        c.prefix = way;
        c.gateTicks = (int)way.size();
        c.driveOption = (int)d.driveAt;
        if (k < leg.ways.size()) {
            c.legChanges = leg.ways[k].changes;
            c.legFast = leg.ways[k].fastChanges;
            c.legRoom = leg.ways[k].room;
        }
        d.candidates.push_back(std::move(c));
        added++;
    }
    o.result = fmt::format("{} way{} in", added, added == 1 ? "" : "s");
}

// What one option's ideas came to, for the handoff's log line.
std::string AbsensePathfinder::driveOutcome(const Decision& d, int option) const {
    int ways = 0;
    int repeats = 0;
    int judged = 0;
    int longest = INT_MIN;
    int needed = 0;
    for (size_t i = 0; i < d.candidates.size(); i++) {
        const Candidate& c = d.candidates[i];
        if (c.driveOption != option) continue;
        ways++;
        if (!c.evaluated || c.inputs.empty()) continue;
        if (std::find(d.tried.begin(), d.tried.end(), i) == d.tried.end()) {
            repeats++;  // what already led nowhere from this tick (the tabu)
            continue;
        }
        judged++;
        if (c.survived - c.gateTicks > longest) {
            longest = c.survived - c.gateTicks;
            needed = driveBar(d, c) - c.gateTicks;
        }
    }
    if (judged == 0) {
        if (repeats > 0) return fmt::format("{} way{} in, each a dead end already tried from here", ways, ways == 1 ? "" : "s");
        return fmt::format("{} way{} in, none could be run on", ways, ways == 1 ? "" : "s");
    }
    if (longest < 0) return fmt::format("{} way{} in, the best dies {} ticks before the gate", ways, ways == 1 ? "" : "s", -longest);
    return fmt::format("{} way{} in, the best lives {} ticks past the gate of {} needed", ways, ways == 1 ? "" : "s", longest,
                       needed);
}

// No option of the gate got through, or there was no gate to aim at: today's
// verdict decides this one, and the log says why (step 6 replaces this).
void AbsensePathfinder::driveHandoff(Decision& d) {
    m_stats.driveHandoffs++;
    if (d.driveOptions.empty()) {
        m_stats.driveNoGate++;
        // Past the last gate a level's end decides here hundreds of times:
        // each reason the first time it comes up in a run, and every 50th after.
        if (m_driveWhy != d.driveWhy) {
            m_driveWhy = d.driveWhy;
            m_driveWhyCount = 0;
        }
        if (m_driveWhyCount++ % 50 == 0)
            log("tick %llu: route: %s; today's engine decides (%llu times so far)", (unsigned long long)d.tick,
                d.driveWhy.c_str(), (unsigned long long)m_stats.driveNoGate);
        return;
    }
    std::string tried;
    for (const Decision::DriveOption& o : d.driveOptions) {
        if (o.result.empty()) continue;
        tried += fmt::format("{}{}: {}{}", tried.empty() ? "" : "; ", o.label, o.result,
                             o.legStats.empty() ? std::string() : " (" + o.legStats + ")");
    }
    devlog::log(devlog::Cat::AbsensePathfinder,
                fmt::format("tick {}: route: gate x {:.0f} ({}) - no option got through ({}); today's engine decides "
                            "this one",
                            d.tick, d.driveGateX, d.driveWhat, tried));
}

// GucciBot (2026-11-15, pf lane): a decision (or one player's pass of a
// two-player one) that took over 30 s says where its time went: GRIEF had
// single decisions of 205-367 s among ones of 7-25 s, and the log could not
// say which part. Thinking is the slices' time, a stage at a time (each slice
// counts toward the stage it began in; `slice` is the one still running, in
// `bucket`); the rest of the wall clock went on the game's frames in between.
// Logging only: nothing here decides anything.
void AbsensePathfinder::logSlowDecision(const Decision& d, int bucket, double slice) {
    const double took = secondsSince(d.began);
    if (took <= 30.0) return;
    double sec[9];
    for (int i = 0; i < 9; i++) sec[i] = d.stageSec[i];
    sec[std::clamp(bucket, 0, 8)] += slice;
    double thinking = 0.0;
    for (double v : sec) thinking += v;
    static const char* kStageNames[9] = {"route legs",  "steered ideas", "card", "card's best", "search",
                                         "other ideas", "verdict",       "trim", "set-up"};
    std::string parts;
    for (int i = 0; i < 9; i++) {
        if (sec[i] < 0.05) continue;
        if (!parts.empty()) parts += ", ";
        parts += fmt::format("{} {:.1f} s", kStageNames[i], sec[i]);
    }
    const int frames = std::max(1, d.frames);
    log("tick %llu: this decision took %.1f s, %.1f s of it thinking in %d slices (%s); %d frames, the game's own "
        "share %.1f ms a frame, slices given %.1f ms a frame; %zu ideas, %zu judged, %d card rounds%s%s",
        (unsigned long long)d.tick, took, thinking, d.slices + 1, parts.c_str(), d.frames, d.gameMsSum / frames,
        d.budgetMsSum / frames, d.candidates.size(), d.tried.size(), d.gpuRound,
        d.pair ? (d.player2 ? ", player 2's pass" : ", player 1's pass") : "", m_probe.active ? ", from a kept start" : "");
}

void AbsensePathfinder::decide() {
    auto* bot = Bot::get();
    auto* pl = PlayLayer::get();
    if (!pl) return;
    Decision& d = m_decision;
    const auto sliceStart = std::chrono::steady_clock::now();
    // GucciBot (2026-11-15, pf lane): ... and toward the stage this slice
    // began in (8: the set-up), for a slow decision's log line (Decision::
    // stageSec). Logging only.
    const int sliceBucket = d.active ? std::clamp((int)d.stage, 0, 7) : 8;
    struct SliceTimer {
        double& into;
        Decision& d;
        int bucket;
        std::chrono::steady_clock::time_point at;
        ~SliceTimer() {
            const double s = secondsSince(at);
            into += s;
            d.stageSec[bucket] += s;
            d.slices++;
        }
    } sliceTimer{m_stats.secondsSim, d, sliceBucket, sliceStart};

    if (!d.active) {
        const auto& cfg = SLSettings::get()->pathfinder;
        const double tps = bot->updater().getTps();
        d = Decision{};
        d.active = true;
        d.began = sliceStart;
        d.H = std::clamp((int)std::lround(std::max(kLookahead, kMinLookahead) * tps), kMinHorizon, kMaxHorizon);
        d.K = std::max(6, d.H / 3);
        d.margin = std::max(3, d.H / 8);
        d.tick = m_probe.active ? m_probe.tick : m_ahead.active ? m_ahead.tick : currentTick();
        d.level = widenLevel(d.tick);  // 0 unless a spot every stop failed at is ahead (see escalate)
        // Repairing a dead end from a stop further back than the look-ahead
        // reaches: the ideas are run as far as the spot being repaired (up
        // to 3 s), or the verdict could not tell whether one gets past it
        // and would send the search back into the same trap on the word of
        // "lasts the whole horizon" (44 times over on one pit). What is
        // played per decision (K) stays as it was.
        // ... and the same after the resume, until the path is past the spot:
        // the decisions right after a resume were back on the plain horizon,
        // could not see the death 1143 ticks ahead, approved anything that
        // "lasts the whole horizon", left the one route that gets past, and
        // walked into the same death forever (Sonic Wave, 40%).
        const uint64_t seeTo = m_repair.active ? m_repair.deathTick : m_lastResume.valid ? m_lastResume.deathTick : 0;
        // How far past the spot an idea has to be seen getting (see the bar
        // below); the horizon reaches at least that far past it too.
        const int clear = std::max(8, d.margin / 8);
        if (seeTo > d.tick) {
            const uint64_t dist = seeTo - d.tick + (uint64_t)(2 * d.margin);
            // kMaxHorizon is a count of 240-TPS ticks (16.7 s there, 4 s at
            // 1000 TPS), while the floor the walk back puts down is
            // kMaxRepairSeconds of real time: at 1000 TPS that floor is 6000
            // ticks back and this cap was 4000, so a stop at the floor could
            // not see the spot it was repairing at all - the case the comment
            // above is about. Scaled with the tick rate, the cap is the same
            // stretch of time at any rate.
            const int maxTicks = (int)std::lround(kMaxHorizon * std::max(1.0, tps / 240.0));
            // ... and as far back as a widened spot's floor may go (a second more
            // a level, see escalate), or a stop below the old floor could not see
            // the spot and would approve ideas that only survive the horizon.
            const double seeSeconds = std::min(kMaxWidenSeconds, kMaxRepairSeconds + (double)d.level);
            // GucciBot (2026-09-30): ... and the clearance past it. The floor is
            // put down exactly seeSeconds before the death (beginRepair,
            // beginBacktrack, escalate), so capped at seeSeconds a stop there
            // saw up to the death tick and not one tick past it: no idea from
            // the floor could ever be seen getting through.
            const int cap = std::max(d.H, std::min(maxTicks, (int)std::lround(seeSeconds * tps) + clear));
            d.H = std::clamp((int)std::min<uint64_t>(dist, (uint64_t)cap), d.H, cap);
        }
        // The bar an idea has to clear to be worth playing (the verdict's
        // "need"), settled here from the horizon and the margin this decision
        // was set up with, so the verdict does not work the same one out a
        // second time and the two cannot drift apart.
        d.need = d.margin;
        if (seeTo > d.tick) {
            // Past the spot, and a little - not past it by a whole margin as
            // well. At 2000 TPS the margin is 500 ticks, so a stop 1067 ticks
            // before the death was asking one decision for 1567: 253 units of
            // x, eight more gaps of the orb corridor, done in one go or the
            // stop was thrown away. Getting past the spot is what a repair is
            // for; the clearance only stops an idea that dies on the very next
            // tick past it from counting as a way through (clear, above).
            // ... at every distance: kept at no less than the margin, a stop 50 ticks before the death needed 500 at
            // 1000 TPS and threw away an idea lasting 351 (tick 5290), while stops further back asked distance + clearance.
            const uint64_t toSpot = seeTo - d.tick;
            if (m_repair.active) {
                // GucciBot (2026-09-30): never less than past the spot while
                // repairing. Capped at the horizon (the min below), a stop that
                // could not see past the spot asked only to last the whole
                // horizon, and at the floor, whose horizon ended on the death
                // tick itself, that approved ideas that only reached the wall:
                // Bloodbath's UFO went from the floor at 7236 into the death at
                // 8676 on "lasts >=1440" nine times, a different nudge of the
                // same plan each pass. The horizon now reaches past the spot
                // down to the floor; a stop that still cannot see past it
                // approves nothing on the horizon alone, and the floor then
                // plays its best idea for the game's word or widens the spot
                // (see the verdict).
                d.need = (int)std::min<uint64_t>(toSpot, (uint64_t)(INT_MAX / 2)) + clear;
            } else {
                d.need = (int)std::min<uint64_t>(toSpot, (uint64_t)(d.H - clear)) + clear;
            }
        }
        // Two-player mode: player 1 is decided first with player 2 carrying
        // on, then player 2 with player 1's choice (the second pass).
        d.pair = m_probe.active ? m_probe.pair : m_ahead.active ? m_ahead.pair : separateNow();
        d.player2 = d.pair && m_pairSecondPass;
        if (!d.pair) m_pairSecondPass = false;
        d.held = m_probe.active ? (d.player2 ? m_probe.held2 : m_probe.held)
                 : m_ahead.active ? (d.player2 ? m_ahead.held2 : m_ahead.held)
                                  : playerHeld(d.player2);
        if (d.pair) {
            if (d.player2) {
                d.other = m_pairChosen1;
                d.otherHeld = m_pairHeld1;
            } else {
                d.otherHeld = m_probe.active ? m_probe.held2 : m_ahead.active ? m_ahead.held2 : playerHeld(true);
                if (m_planIndex < m_plan2.size()) d.other.assign(m_plan2.begin() + (std::ptrdiff_t)m_planIndex, m_plan2.end());
                const TickInput last = d.other.empty() ? TickInput{0, d.otherHeld} : d.other.back();
                while ((int)d.other.size() < d.H) d.other.push_back({0, last.held});
            }
            d.other.resize((size_t)d.H);
        }
        // How much of a plan gets played before the next decision: the
        // flying kinds drift from the simulation sooner, so less for them.
        // Clicks inside this window are the ones that count against an idea.
        PlayerObject* who = d.player2 ? pl->m_player2 : pl->m_player1;
        const bool flyingNow = m_probe.active ? (d.player2 ? m_probe.flying2 : m_probe.flying)
                               : m_ahead.active ? (d.player2 ? m_ahead.flying2 : m_ahead.flying)
                                                : (who && (who->m_isDart || who->m_isShip || who->m_isBird || who->m_isSwing));
        d.window = flyingNow ? std::max(1, std::min(d.K, (int)std::lround(120.0 * std::max(1.0, tps / 240.0)))) : d.K;
        d.flying = flyingNow;
        m_prefixLength = d.K;
        m_decisionTick = d.tick;
        // Step R5: the first decision after going back for a dead end, at the
        // tick it went back to, takes the route there (see beginBacktrack).
        d.forceRoute = m_forceRouteAt == d.tick && !m_probe.active && !m_ahead.active && !d.pair;
        m_forceRouteAt = UINT64_MAX;
        // GucciBot (2026-11-16, pf2 lane; pf_fork_jump): the decision a fork
        // jump went back to (escalate) drives into the portal.
        d.forkForce = m_forkForceAt == d.tick && !m_probe.active && !m_ahead.active && !d.pair;
        if (!m_probe.active && !m_ahead.active) m_forkForceAt = UINT64_MAX;
        if (!d.player2) m_stats.decisions++;
        d.candidates.reserve(256);
        // Carrying on with the previous plan is always one of the ideas.
        const std::vector<TickInput>& previous = d.player2 ? m_plan2 : m_plan;
        // The verified rest of the last plan counts whenever this decision is
        // about the tick it starts at (after a probe's plan has been played
        // too, not only when deciding ahead), and it is kept whole: cut to
        // the horizon, a 1335-tick tail looked no better than a steer that
        // dies just past it, and its remainder was thrown away each time.
        const bool tailFits = !d.player2 && m_planTailTick == d.tick && !m_planTail.empty();
        if (tailFits || (!m_ahead.active && m_planIndex < previous.size())) {
            std::vector<TickInput> rest = tailFits ? m_planTail
                                                   : std::vector<TickInput>(previous.begin() + (std::ptrdiff_t)m_planIndex, previous.end());
            const TickInput last = rest.back();
            while ((int)rest.size() < d.H) rest.push_back({0, last.held});
            addCandidate(d.candidates, std::move(rest), "continue", d.held);
            d.candidates.back().carryOn = true;
        }
        // What got it past here in an earlier run goes first: judged like
        // any other idea, but if it still works the decision is one idea.
        d.hard = m_repair.active;
        // The same script twice is the same answer twice: two ideas that come
        // out the same vector would each cost a whole-horizon run. (TickInput has no
        // operator==; comparing a dozen scripts is microseconds.)
        auto sameScript = [](const std::vector<TickInput>& a, const std::vector<TickInput>& b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); i++) {
                if (a[i].presses != b[i].presses || a[i].held != b[i].held) return false;
            }
            return true;
        };
        auto seen = [&](const std::vector<TickInput>& s) {
            for (const Candidate& c : d.candidates) {
                if (c.steer == 0 && sameScript(c.inputs, s)) return true;
            }
            return false;
        };
        const bool learning = SLSettings::get()->pathfinder.learn && absense::memory::Store::get().isOpen();
        if (learning) {
            auto& mem = absense::memory::Store::get();
            const Trajectory::StartState st = decisionState(d);
            d.situation = mem.situation(st, m_repair.active);
            std::vector<size_t> known;
            mem.nearby(st, known);
            for (const size_t i : known) {
                const auto& sol = mem.level().solutions[i];
                char name[64];
                std::snprintf(name, sizeof(name), "remembered #%zu", i);
                std::vector<TickInput> expanded = absense::memory::Store::expand(sol.events, d.H, d.held);
                mem.used(i);  // looked at either way
                if (seen(expanded)) continue;  // the same idea again: one run is enough
                addCandidate(d.candidates, std::move(expanded), name, d.held);
                d.candidates.back().memoryIndex = (int)i;
                m_stats.remembered++;
            }
        }
        // A stop of a repair: what was played from here into the dead end, with one of its inputs moved a few ticks.
        // Nothing else at a stop can move a jump a second before a wall (the search branches no more than 128 ticks
        // before the death it hits). Judged whole with the first ideas; an unchanged copy is the tabu's.
        if (m_repair.active && !d.pair && d.tick >= m_stats.startTick && d.tick < m_repair.from) {
            const size_t from = (size_t)(d.tick - m_stats.startTick);
            if (from < m_repair.failed.size()) {
                const int played = (int)std::min<size_t>(m_repair.failed.size() - from, (size_t)d.H);
                std::vector<TickInput> path(m_repair.failed.begin() + (std::ptrdiff_t)from,
                                            m_repair.failed.begin() + (std::ptrdiff_t)(from + (size_t)played));
                const TickInput last = path.back();
                while ((int)path.size() < d.H) path.push_back({0, last.held});
                std::vector<int> events;
                bool state = d.held;
                for (int i = 0; i < played && events.size() < 12; i++) {
                    if (path[(size_t)i].presses > 0 || path[(size_t)i].held != state) events.push_back(i);
                    state = path[(size_t)i].held;
                }
                const int unit = std::max(1, (int)std::lround(std::max(1.0, tps / 240.0)));
                char name[64];
                for (size_t e = 0; e < events.size(); e++) {
                    const int at = events[e];
                    const int prev = e > 0 ? events[e - 1] : -1;
                    int next = d.H;
                    {
                        bool s = path[(size_t)at].held;
                        for (int i = at + 1; i < played; i++) {
                            if (path[(size_t)i].presses > 0 || path[(size_t)i].held != s) {
                                next = i;
                                break;
                            }
                            s = path[(size_t)i].held;
                        }
                    }
                    const bool before = at == 0 ? d.held : path[(size_t)at - 1].held;
                    const TickInput moved = path[(size_t)at];
                    for (const int step : {-4, -2, -1, 1, 2, 4}) {
                        const int to = at + step * unit;
                        if (to < 0 || to <= prev || to >= next || to >= d.H) continue;
                        std::vector<TickInput> v = path;
                        if (to > at) {
                            for (int t = at; t < to; t++) v[(size_t)t] = TickInput{0, before};
                        } else {
                            for (int t = to + 1; t <= at; t++) v[(size_t)t] = TickInput{0, moved.held};
                        }
                        v[(size_t)to] = moved;
                        if (seen(v)) continue;  // already an idea here (the macro's, the memory's): one run is enough
                        std::snprintf(name, sizeof(name), "played, input %d moved %+d", at, to - at);
                        addCandidate(d.candidates, std::move(v), name, d.held);
                    }
                }
            }
        }
        // Step R4 of AI_PATHFINDER_PLAN.md: the planned route's way to its next
        // gate, as the physics map finds it from this decision's state. One
        // more idea, judged like the rest; when the search runs out of room
        // or time, or no way exists, the usual ideas carry on alone.
        // GucciBot (docs/ROUTE_ENGINE_PLAN.md step 3): searched a slice at a
        // time (the Route stage below) instead of holding the game up for up to
        // a fifth of a second at every decision; the other ideas are made when
        // it is back, after its own, as before.
        // GucciBot (2026-10-23): a stop of a repair whose spot has beaten it
        // before also runs a rescue leg past the death (see beginRescueLeg).
        d.rescue = rescueWanted(d);
        bool routeOut = false;
        if (d.forkForce) {
            // GucciBot (2026-11-16, pf2 lane; pf_fork_jump): a route drive with
            // one option, the portal the path passed: its leg searches for a
            // way to cross the portal's x touching it (the leg's own test that
            // the object fired), and a way that also lives as far as the
            // drive's bar is played as far as the portal. None: today's
            // verdict decides with the ways found among its ideas.
            const ForkGate& g = m_forkForced.gate;
            d.drives = true;
            d.clear = clear;
            // GucciBot (2026-11-16, pf3 lane): the bar is a drive's own (live
            // `clear` past the portal), not the repair's: the jump is there to
            // change the route, and the way past the old dead end is on the old
            // route. Held to the repair's need (to see past the old spot, 2179
            // ticks on Forest Temple) every way into the robot portal - the way,
            // then a plain steer - died 137 ticks into the robot part, the drive
            // never passed, today's engine took the old fly-over again, and the
            // jump changed nothing. Played to the crossing, the decisions after
            // it are the ordinary ones, from the portal's mode and speed.
            d.driveNeed = 0;
            d.driveJudged = d.candidates.size();
            // ... and a speed portal stacked on the mode portal (or a mode
            // portal on the speed portal) is taken with it: the band is where
            // both bands overlap, or the drive can take the mode and miss the
            // speed the next part is built for.
            float lo = g.lo, hi = g.hi;
            std::string with;
            for (const ForkGate& o2 : m_forkGates) {
                if (o2.uid == g.uid || std::abs(o2.x - g.x) > kForkStackX || (o2.mode >= 0) == (g.mode >= 0)) continue;
                const float l = std::max(lo, o2.lo), h = std::min(hi, o2.hi);
                if (h - l < kForkStackMinBand) continue;
                lo = l;
                hi = h;
                with += fmt::format(" and the {} at x {:.0f}", o2.what, o2.x);
            }
            Decision::DriveOption o;
            o.x = g.x;
            o.lo = lo;
            o.hi = hi;
            o.uid = g.uid;
            o.mustFire = true;
            o.gapLo = lo;
            o.text = fmt::format("touch {:.0f}-{:.0f} at the {}, x {:.0f}{} (a fork the path passed)", lo, hi, g.what, g.x,
                                 with);
            o.label = fmt::format("touch {:.0f}-{:.0f}", lo, hi);
            d.driveGateX = g.x;
            d.driveWhat = g.what;
            d.driveOptions.push_back(std::move(o));
            log("tick %llu: route fork: driving into the %s at x %.0f (y %.0f; passed at y %.0f, tick %llu)",
                (unsigned long long)d.tick, g.what, g.x, g.y, m_forkForced.playerY,
                (unsigned long long)m_forkForced.tick);
            routeOut = beginDriveLeg(d);
            if (!routeOut) {
                log("tick %llu: route fork: its leg could not run (%s); today's engine decides",
                    (unsigned long long)d.tick, d.driveOptions.front().result.c_str());
                driveHandoff(d);
            }
        } else if (absense::route::drivesEnabled() && !d.pair) {
            // GucciBot (docs/ROUTE_ENGINE_PLAN.md step 5), Route drives: this
            // decision's target is the next gate, seen from the decision's own
            // state - a kept start's, or the end of the plan playing when it is
            // decided ahead - not from the live player, and not from the route
            // planned once from the level's start. The gate's options, best
            // first by the cost to go (FREE last), are tried one leg at a time
            // in the Route stage below.
            d.drives = true;
            d.clear = clear;
            d.driveNeed = seeTo > d.tick ? std::min(d.need, d.H) : 0;
            d.driveJudged = d.candidates.size();  // the ideas made above are the usual stages' to judge
            const Trajectory::StartState st = decisionState(d);
            auto const* atlas = absense::route::atlasFor(pl);
            if (pl->m_isPlatformer) {
                d.driveWhy = "a platformer level has no way forward to plan";
            } else if (st.goingLeft) {
                d.driveWhy = fmt::format("the player is going left at x {:.0f} (the gates are planned rightwards)", st.x);
            } else if (!atlas) {
                d.driveWhy = "no level map yet";
            } else {
                // At the crossing the last drive was played to, the next gate
                // is looked for from that gate's x: the crossing lands up to a
                // tick's travel past it, which can be in the next column, and
                // nextChoices starts after the column it is given - a gate in
                // that next column would be passed over.
                float fromX = st.x;
                if (d.tick == m_driveCrossTick && st.x >= m_driveCrossX &&
                    st.x - m_driveCrossX < absense::route::kColumnWidth)
                    fromX = m_driveCrossX;
                for (auto const& r : absense::route::nextChoices(*atlas, fromX, st.y, st.upsideDown ? 1 : 0)) {
                    if (r.gate < 0 || (size_t)r.gate >= atlas->gates.size()) continue;
                    auto const& g = atlas->gates[(size_t)r.gate];
                    Decision::DriveOption o;
                    o.x = r.x;
                    o.lo = r.option.band.lo;
                    o.hi = r.option.band.hi;
                    o.uid = r.option.objectUid;
                    o.mustFire = r.option.mustFire;
                    o.mustNotFire = r.option.mustNotFire;
                    o.free = r.option.kind == absense::route::OptionKind::Free;
                    o.gapLo = r.option.opening >= 0 && (size_t)r.option.opening < g.options.size()
                                  ? g.options[(size_t)r.option.opening].lo
                                  : o.lo;
                    o.text = absense::route::describe(g, r.option);
                    o.label = fmt::format("{} {:.0f}-{:.0f}", absense::route::optionKindName(r.option.kind), o.lo, o.hi);
                    if (d.driveOptions.empty()) {
                        d.driveGateX = g.x;
                        d.driveWhat = *g.what ? g.what : absense::route::gateKindName(g.kind);
                    }
                    d.driveOptions.push_back(std::move(o));
                }
                if (d.driveOptions.empty()) d.driveWhy = fmt::format("no gate ahead of x {:.0f}", st.x);
            }
            routeOut = beginDriveLeg(d);
            if (!routeOut) driveHandoff(d);
        } else if (absense::route::guidanceEnabled() && !d.pair) {
            auto const* route = absense::route::guidePlan(pl);
            auto* traj = bot->trajectory().unsafeInner();
            if (route && !route->routes.empty() && traj) {
                Trajectory::LegGoal goal;
                goal.inDecision = true;
                goal.held = d.held;
                goal.maxTicks = d.H;
                goal.frontierCap = 128;
                // Steps, not milliseconds (step 1c): the same leg comes out the
                // same on every run, however it is sliced. The clock, over all
                // the slices, is only a safety stop.
                goal.maxSteps = 15000;
                goal.maxMs = 2000.0;
                goal.dotsEvery = 0;
                goal.witnesses = 3;
                goal.calmTicks = calmTicks();
                for (auto const& w : route->routes.front().points) goal.gates.push_back({w.x, w.band.lo, w.band.hi});
                Trajectory::Leg refused;
                if (traj->beginLeg(pl, goal, refused)) routeOut = true;
                else takeRouteLeg(d, refused);
            }
        }
        // The rescue leg here when no route leg is out; otherwise after it, in
        // the Route stage (one leg search runs at a time).
        if (!routeOut && d.rescue) routeOut = beginRescueLeg(d);
        if (routeOut) {
            d.routeLeg = true;
            d.stage = Decision::Route;
        } else {
            finishIdeas(d);
        }
    }

    const int H = d.H;
    // Step R4: with the planned route followed, a route idea that reaches its
    // gate alive (in the exact simulation) and clears this decision's bar
    // goes ahead of every other idea that does not finish the level.
    // Not with Route drives (step 5): a drive's ideas get through on the
    // drive's own bar, and when none does, today's verdict decides with them
    // as ordinary ideas - ahead of everything, one that lives to its gate but
    // not `clear` past it would be played straight into what kills it there.
    const bool guided = absense::route::guidanceEnabled() && !absense::route::drivesEnabled();
    auto routeViable = [&](const Candidate& c) {
        return guided && c.gateTicks > 0 && c.evaluated && c.survived >= c.gateTicks && c.survived >= std::min(d.need, H);
    };
    auto better = [&](const Candidate& a, const Candidate& b) {
        if (a.complete != b.complete) return a.complete;
        if (!a.complete) {
            const bool ar = routeViable(a), br = routeViable(b);
            if (ar != br) return ar;
        }
        // Among ideas that last the whole horizon, the verified rest of the
        // last plan beats a fresh one (which used to win on fewer clicks).
        if (a.survived >= H && b.survived >= H && a.carryOn != b.carryOn) return a.carryOn;
        if (a.survived != b.survived) return a.survived > b.survived;
        // Lasting the same ticks but ending further into the level: a speed
        // portal or a teleport carried one of them on. In whole blocks, so
        // the fraction of a tick never decides it, and 0 for both wherever
        // "further" means nothing (see reachOf).
        // ... and only between ideas that did not last the whole look: among
        // full-horizon survivors a longer reach means one of them clicked a
        // dash orb or crossed a speed portal, and fewest clicks decides those.
        if (a.survived < H && b.survived < H && a.reach != b.reach) return a.reach > b.reach;
        if (a.eventsWindow != b.eventsWindow) return a.eventsWindow < b.eventsWindow;
        if (a.events != b.events) return a.events < b.events;
        return a.firstEvent > b.firstEvent;
    };
    // Step R5: of the route ideas judged so far, the best one that gets to its
    // gate alive (-1: none).
    // (`need`: also lasting that long - the forced verdict asks for the
    // decision's own bar, docs/ROUTE_ENGINE_PLAN.md step 1b.)
    auto routeReached = [&](int need = 0) {
        int pick = -1;
        for (const size_t i : d.tried) {
            const Candidate& c = d.candidates[i];
            if (c.gateTicks <= 0 || !c.evaluated || c.survived < c.gateTicks || c.survived < need) continue;
            if (pick < 0 || better(c, d.candidates[(size_t)pick])) pick = (int)i;
        }
        return pick;
    };
    // ... or the best is a route idea the verdict will take anyway (better()
    // puts it first), or one a dead end came back here to take: the hundreds
    // of other ideas would be judged for nothing.
    auto haveFull = [&]() {
        return (d.best >= 0 && (d.candidates[(size_t)d.best].complete || d.candidates[(size_t)d.best].survived >= H ||
                                routeViable(d.candidates[(size_t)d.best]))) ||
               (d.forceRoute && routeReached(std::min(d.need, d.H)) >= 0);
    };
    // Judges the ideas [d.next, end) a slice at a time; true once they are all
    // done (or one of them settled it).
    auto judge = [&](size_t end, bool stopOnCalm) {
        while (d.next < end && mayWork()) {
            Candidate& c = d.candidates[d.next++];
            if (c.evaluated && !c.screen) continue;  // judged in full by an earlier stage (the card's ideas sit inside the ordinary ideas' range): not twice
            // GucciBot (2026-11-19, orbs lane): with the backup plan on, the
            // tabu is asked of what the idea comes to with its orb clicks
            // (after evaluate, below): an idea that led nowhere here as it was
            // may not with a click, and one a click turns into what led
            // nowhere is skipped.
            if (!m_orbBackup && !c.inputs.empty() && isTabu(d.tick, c.inputs, d.player2)) continue;
            const int hz = c.screen && d.screenHorizon > 0 ? d.screenHorizon : H;
            // Exact shortcut: every input before an idea's first event is
            // "keep"'s own, so an idea that changes nothing up to and
            // including the tick keep dies at (or over the whole look, when
            // keep outlasts it) ends exactly as keep did. The simulation is
            // deterministic: this is the run's own answer, not a guess.
            if (!c.evaluated && c.steer == 0 && c.claimed < 0 && !c.inputs.empty() && d.keep >= 0 &&
                (int)(d.next - 1) != d.keep) {
                const Candidate& k = d.candidates[(size_t)d.keep];
                if (k.evaluated && !k.screen && !k.inputs.empty()) {
                    const int kEnd = std::min(k.survived, hz);          // keep's ticks inside this look
                    const bool kDies = !k.complete && k.survived < hz;  // ... and it dies inside it
                    const int firstMayDiffer = kDies ? kEnd + 1 : kEnd;
                    if (c.firstEvent < 0 || c.firstEvent >= firstMayDiffer) {
                        c.survived = kEnd;
                        c.complete = k.complete && k.survived <= hz;
                        c.killerStatic = kDies && k.killerStatic;
                        c.killerId = kDies ? k.killerId : 0;
                        c.killerX = k.killerX;
                        c.killerY = k.killerY;
                        c.reach = k.reach;  // the same path over this look: it ends where keep ended
                        c.evaluated = true;
                        // GucciBot (2026-11-19, orbs lane): keep with the backup
                        // plan's orb clicks in it (never outside the plan). Up to
                        // this idea's first event its script is keep's own, so
                        // keep's clicks before that event (the ones inside this
                        // look) go in with keep's outcome: with them its script
                        // is keep's as played up to the tick keep dies at (all
                        // of keep's clicks are before it), or over the whole
                        // look - so the outcome is this script's own.
                        if (!k.orbAt.empty()) {
                            const int upTo = c.firstEvent < 0 ? hz : std::min(hz, c.firstEvent);
                            std::vector<int> copied;
                            for (const int t : k.orbAt) {
                                if (t < upTo && (size_t)t < c.inputs.size() && (size_t)t < k.inputs.size())
                                    copied.push_back(t);
                            }
                            if (!copied.empty()) {
                                const int own = c.firstEvent;
                                c.orbRaw = c.inputs;
                                for (const int t : copied) c.inputs[(size_t)t] = k.inputs[(size_t)t];
                                c.orbAt = std::move(copied);
                                c.orbFrom = std::min(k.orbFrom, hz);
                                countEvents(c, d.held, d.window);
                                c.firstEvent = own;
                            }
                        }
                    }
                }
            }
            d.scratchTrace.clear();
            if (!evaluate(c, hz, d.held, c.screen ? nullptr : &d.scratchTrace)) break;
            if ((c.steer > 0 || m_orbBackup || m_clicks.on()) && isTabu(d.tick, c.inputs, d.player2)) {
                // (orbs lane) A first look's idea that is a dead end here is no
                // idea for the whole horizon either, as before the plan.
                if (m_orbBackup && c.screen) c.evaluated = false;
                continue;
            }
            if (c.inputs.empty()) continue;  // a steer that found nothing: not an idea
            if (c.screen) continue;  // only a first look: it does not count as an idea yet
            d.tried.push_back(d.next - 1);
            if (d.best < 0 || better(c, d.candidates[(size_t)d.best])) d.best = (int)d.next - 1;
            if (d.best == (int)d.next - 1 && !d.scratchTrace.empty()) {
                // The winner's own samples: the commit takes its trace from
                // here instead of running the same script a third time.
                d.bestTrace.swap(d.scratchTrace);
                d.bestTraceFor = d.best;
                d.bestTraceTick = currentTick();
            }
            if (c.complete) return true;  // reaching the end beats everything
            // The verified rest of the last plan still lasting the whole
            // horizon, and a tick late as well: that settles it in one run,
            // and the steers are not simulated at all.
            // Not with route ideas to judge (step R4): the rest of the last
            // plan is a steer past the last gate, and settling on it would let
            // that steer carry the run past the next gates with the route
            // never asked.
            if (c.carryOn && c.survived >= H && !d.routeIdeas && robust(c, H, d.held, H)) {
                d.slackChosen = (int)d.next - 1;  // already checked a tick late: the verdict need not run it again
                d.slackDone = true;
                return true;
            }
            if (c.survived >= H) {
                d.fullSurvivors++;
                // Once something calm survives the whole horizon, or enough
                // ideas do, the rest is not needed.
                if (stopOnCalm && (c.events == 0 || d.fullSurvivors >= 6)) return true;
            }
        }
        return d.next >= end;
    };

    // ---- the route's leg search, a slice at a time (step 3), and a repair's
    // rescue leg after it
    if (d.stage == Decision::Route && !d.drives) {
        auto* traj = bot->trajectory().unsafeInner();
        if (d.routeLeg && traj && traj->legActive()) {
            if (!traj->stepLeg(m_deadline)) return;  // more next time
            if (d.rescueLeg) takeRescueLeg(d, traj->finishLeg());
            else takeRouteLeg(d, traj->finishLeg());
        } else if (d.rescueLeg) {
            log("tick %llu: rescue leg to x %.0f: its search was dropped", (unsigned long long)d.tick, d.rescueX);
        }
        d.routeLeg = false;
        d.rescueLeg = false;
        if (d.rescue && beginRescueLeg(d)) {
            d.routeLeg = true;
            return;  // its slices from the next call on
        }
        finishIdeas(d);
    }

    // ---- Route drives (step 5): the gate's options one leg at a time, each
    // leg's ways judged as soon as it is back (a run each, steered on past the
    // gate), until one gets through; then the drive's verdict, and none of the
    // other ideas. No option gets through: the other ideas are made and today's
    // verdict decides, with the ways found among them.
    if (d.stage == Decision::Route && d.drives) {
        auto* traj = bot->trajectory().unsafeInner();
        for (;;) {
            if (d.routeLeg) {
                if (traj && traj->legActive()) {
                    if (!traj->stepLeg(m_deadline)) return;  // more next time
                    takeDriveLeg(d, traj->finishLeg());
                } else if (d.driveAt < d.driveOptions.size()) {
                    d.driveOptions[d.driveAt].result = "its search was dropped";
                }
                d.routeLeg = false;
            }
            while (d.driveJudged < d.candidates.size()) {
                const size_t i = d.driveJudged;
                Candidate& c = d.candidates[i];
                if (c.driveOption < 0 || c.evaluated) {
                    d.driveJudged++;
                    continue;
                }
                if (!mayWork()) return;  // more next time
                d.driveJudged++;
                // Over the whole horizon, as every other idea: only the bar
                // decides whether it gets through, but the dead ends a repair
                // forbids at a stop are prefixes of up to a third of the horizon
                // (isTabu), and a script shorter than one never matches it - a
                // way that already failed from here would be played again.
                d.scratchTrace.clear();
                if (!evaluate(c, H, d.held, &d.scratchTrace)) return;
                if (c.inputs.empty()) continue;  // nothing could be steered from here
                if (isTabu(d.tick, c.inputs, d.player2)) continue;  // already led nowhere from this tick
                d.tried.push_back(i);
                if (d.best < 0 || better(c, d.candidates[(size_t)d.best])) d.best = (int)i;
                if (d.best == (int)i && !d.scratchTrace.empty()) {
                    d.bestTrace.swap(d.scratchTrace);
                    d.bestTraceFor = d.best;
                    d.bestTraceTick = currentTick();
                }
            }
            for (const size_t i : d.tried) {
                if (drivePasses(d, d.candidates[i])) {
                    d.drivePass = true;
                    break;
                }
            }
            if (d.drivePass) break;
            // Nothing of this option got through: the next one.
            if (d.driveAt < d.driveOptions.size()) {
                Decision::DriveOption& o = d.driveOptions[d.driveAt];
                bool found = false;
                for (const Candidate& c : d.candidates) found |= c.driveOption == (int)d.driveAt;
                if (found) o.result = driveOutcome(d, (int)d.driveAt);
                d.driveAt++;
            }
            if (!beginDriveLeg(d)) break;  // none left
            d.routeLeg = true;
        }
        if (d.forkForce) {
            // GucciBot (2026-11-16, pf2 lane; pf_fork_jump): what the fork's drive came to.
            const Decision::DriveOption& o = d.driveOptions.front();
            if (d.drivePass) m_stats.forkTaken++;
            log("tick %llu: route fork: %s - %s%s", (unsigned long long)d.tick, o.text.c_str(),
                o.result.empty() ? "nothing came back" : o.result.c_str(),
                d.drivePass ? "; a way in lives as far as it must: playing it" : "; today's engine decides");
        }
        if (d.drivePass) {
            d.stage = Decision::Verdict;
        } else {
            driveHandoff(d);
            finishIdeas(d);
        }
    }

    // 1. Carrying on and the steered ideas: cheap, and enough most of the time.
    if (d.stage == Decision::Steers) {
        if (!judge(d.steersEnd, false)) return;  // more next time
        d.stage = haveFull() ? Decision::Verdict : Decision::Gpu;
    }

    // 2. Nothing cheap lasts: ask the graphics card, which tries tens of
    // thousands of ideas at once. Its best are run here against a short
    // piece of the horizon, and the best of those over the whole of it.
    if (d.stage == Decision::Gpu) {
        if (d.gpuEnd == 0) {
            d.hard = true;
            const size_t before = d.candidates.size();
            const int round = buildGpuCandidates(d);
            if (round < 0) return;  // another round of it next slice
            const size_t added = (size_t)round;
            d.gpuEnd = before + added;
            if (added == 0) {
                d.stage = Decision::Rest;  // no card: the cheap ideas, then the search
            } else {
                // The card's ideas sit at the end of the list; the ordinary
                // ones in the middle have not been judged yet, so where they
                // were up to is kept and put back afterwards. (Leaving the
                // cursor at the end is what made the whole "rest" stage -
                // every tap, hold, double click and orb spam - be skipped
                // whenever the card was on.)
                d.gpuResume = d.next;
                d.next = before;
                d.screenHorizon = screenTicks(d.H);
            }
        }
        if (d.stage == Decision::Gpu) {
            if (!judge(d.gpuEnd, false)) return;  // more next time
            // The ones that got through the short run, over the whole horizon.
            std::vector<size_t> best;
            for (size_t i = d.steersEnd; i < d.gpuEnd; i++) {
                if (d.candidates[i].screen && d.candidates[i].evaluated) best.push_back(i);
            }
            // Dozens of the card's ideas reach the end of the short look and
            // tie there; without a second and a third key which six go on to
            // the whole horizon is whatever the sort happens to leave.
            const int look = d.screenHorizon;
            std::sort(best.begin(), best.end(), [&](size_t a, size_t b) {
                const Candidate& ca = d.candidates[a];
                const Candidate& cb = d.candidates[b];
                if (ca.survived != cb.survived) return ca.survived > cb.survived;
                // As in better(): among ideas that last the whole look a longer
                // reach means one of them fired a dash orb or crossed a speed
                // portal, and fewest clicks decides those. (Every one of these
                // really was run over the look - keep is not judged until the
                // Rest stage, so the exact shortcut cannot fire here - so the
                // reaches below the look are comparable.)
                if (ca.survived < look && cb.survived < look && ca.reach != cb.reach) return ca.reach > cb.reach;
                // Tied over the look: how far the card saw each one go over the whole horizon.
                // Only between two it scored - an unscored idea is not a worse one.
                if (ca.card >= 0 && cb.card >= 0 && ca.card != cb.card) return ca.card > cb.card;
                return ca.eventsWindow < cb.eventsWindow;
            });
            // Fewest clicks breaks the verdict's ties; it is no guess at what lasts
            // past the look. The ideas that last the whole look take turns by kind
            // of click (one change / two / a few / many), calmest first in each, or
            // the card's longer chains of inputs never got a whole-horizon run.
            {
                size_t tied = 0;
                while (tied < best.size() && d.candidates[best[tied]].survived >= look) tied++;
                std::vector<size_t> byClass[4];
                for (size_t k = 0; k < tied; k++) {
                    const int e = d.candidates[best[k]].eventsWindow;
                    byClass[e <= 1 ? 0 : e <= 2 ? 1 : e <= 8 ? 2 : 3].push_back(best[k]);
                }
                size_t out = 0;
                for (size_t round = 0; out < tied; round++)
                    for (auto& cls : byClass)
                        if (round < cls.size()) best[out++] = cls[round];
            }
            const size_t full = std::min<size_t>(best.size(), 6u * (size_t)(1 + std::min(d.level, 3)));  // more at a widened spot
            const size_t at = d.candidates.size();
            for (size_t k = 0; k < full; k++) {
                Candidate again = d.candidates[best[k]];
                again.screen = false;
                again.evaluated = false;
                again.survived = 0;
                again.claimed = -1;
                // GucciBot (2026-11-19, orbs lane): an idea the backup plan put
                // orb clicks in on the first look is judged over the whole
                // horizon from its own script again (the clicks are chosen anew
                // there). Never outside the plan: orbRaw is empty.
                if (!again.orbRaw.empty()) {
                    const int own = again.firstEvent;
                    again.inputs = std::move(again.orbRaw);
                    again.orbRaw.clear();
                    again.orbAt.clear();
                    again.orbFrom = -1;
                    countEvents(again, d.held, d.window);
                    again.firstEvent = own;
                }
                d.candidates.push_back(std::move(again));
            }
            for (const size_t i : best) d.candidates[i].screen = false;  // the first look is over: not a screen for the Rest stage either
            d.screenHorizon = 0;
            d.gpuEnd = d.candidates.size();
            d.next = at;
            d.stage = Decision::GpuFull;
        }
    }
    if (d.stage == Decision::GpuFull) {
        if (!judge(d.gpuEnd, true)) return;  // more next time
        d.next = d.gpuResume;  // back to the ordinary ideas
        d.stage = haveFull() ? Decision::Verdict : Decision::Rest;  // the hundreds of cheap ideas before the one dear search
    }

    // 2. Nothing cheap lasts: the branching search, in slices.
    if (d.stage == Decision::Search) {
        if (!d.searching) {
            const int effort = std::clamp(SLSettings::get()->pathfinder.effort, 0, 2);
            // The search walks the last plan's verified tail first (when this
            // decision is about where that plan ends) and branches only
            // where it runs out, instead of finding the same way again.
            std::span<const TickInput> base;
            if (!d.player2 && m_planTailTick == d.tick && !m_planTail.empty()) base = m_planTail;
            // At the stops of a repair the search is the last thing tried at
            // every one of many stops: a third of the budget there, so a stop
            // costs a fifth of a second instead of most of one.
            // The budget is simulated ticks, but the horizon it must cover is
            // seconds: at 1000 TPS one run of the horizon is 4000 ticks, so
            // 160000 bought about 40 of them where at 240 TPS it bought 166.
            // Scaled with the tick rate, a search covers the same play at any rate.
            // ... but the horizon is a count of ticks too, and the plain one is
            // capped at kMaxHorizon: at 2000 TPS a run is 4000 ticks, not the
            // 8000 the tick rate asks for, so scaling the budget by the rate as
            // well bought 333 whole-horizon runs where 240 TPS bought 166 - the
            // two scalings multiplied. The scale is whichever is smaller, the
            // rate or how much longer a run really is, so a search covers the
            // same play at any rate and never twice as much.
            const int refHorizon = std::max(1, (int)std::lround(std::max(kLookahead, kMinLookahead) * 240.0));
            const double budgetScale =
                std::max(1.0, std::min(bot->updater().getTps() / 240.0, (double)H / (double)refHorizon));
            const int fullBudget = (int)std::lround(kSearchBudget[effort] * budgetScale);
            // ... but not at the floor. The last stop is the only one whose
            // answer decides between "try something anyway" and giving up, and
            // a third of the budget there is a third of a search: in the orb
            // corridor the first forward decision at tick 867 spent 3.0 s and
            // found an idea lasting 1035 ticks, while the stop at that same
            // tick 867 spent 1.08 s, found one that did not even clear the
            // margin, and so skipped the "trying anyway" branch - four passes
            // over, then it gave up.
            const bool atFloorStop = m_repair.active && d.tick <= m_repair.floor;
            // A stop more than two margins before the death is where the approach can still change: the whole budget.
            const bool farStop = m_repair.active && m_repair.deathTick > d.tick + 2 * (uint64_t)d.margin;
            // A widened spot (see escalate): the whole budget at every stop, and a
            // bigger one a level (up to four times), with every tick a branch point
            // further before each death (see beginSearch). The search is
            // deterministic: the same stop on the same budget is the same answer.
            const int widened =
                (int)std::min<int64_t>((int64_t)fullBudget * (int64_t)(1 + std::min(d.level, 3)), (int64_t)INT32_MAX);
            const int budget = d.level > 0 ? widened
                               : m_repair.active && !atFloorStop && !farStop
                                   ? std::max((int)std::lround(kSearchBudget[0] * budgetScale), fullBudget / 3)
                                   : fullBudget;
            // The same search from the same kept start finds the same script (see memoStart).
            const Trajectory::SimStart* memoFrom = memoStart();
            d.searchMemoFrom = memoFrom;
            d.searchKey = memoFrom ? memoKey(memoFrom, H, d.held, base,
                                             kSearchSalt + ((uint64_t)(uint32_t)budget << 32) + (uint64_t)std::min(d.level, 3))
                                   : std::pair<uint64_t, uint64_t>{0, 0};
            const auto memo = memoFrom ? m_runMemo.find(d.searchKey.first) : m_runMemo.end();
            if (memo != m_runMemo.end() && memo->second.check == d.searchKey.second) {
                RunResult r;
                r.survived = memo->second.survived;
                r.complete = memo->second.complete;
                r.died = memo->second.died;
                r.dualDeath = memo->second.dualDeath;
                d.restEnd = d.candidates.size();
                addSearchCandidate(d.candidates, d.held, H, r, memo->second.script);  // (a copy: evaluate may rehash the memo)
                if (d.candidates.size() > d.restEnd) {
                    Candidate& c = d.candidates.back();
                    d.scratchTrace.clear();
                    // (orbs lane: with the backup plan on, the tabu is asked of
                    // the script with its orb clicks, after evaluate.)
                    if ((m_orbBackup || !isTabu(d.tick, c.inputs, d.player2)) &&
                        evaluate(c, H, d.held, &d.scratchTrace) &&
                        (!m_orbBackup || !isTabu(d.tick, c.inputs, d.player2))) {
                        d.tried.push_back(d.candidates.size() - 1);
                        if (d.best < 0 || better(c, d.candidates[(size_t)d.best])) d.best = (int)d.candidates.size() - 1;
                        if (d.best == (int)d.candidates.size() - 1 && !d.scratchTrace.empty()) {
                            d.bestTrace.swap(d.scratchTrace);
                            d.bestTraceFor = d.best;
                            d.bestTraceTick = currentTick();
                        }
                    }
                }
                d.stage = Decision::Verdict;
            } else {
                const bool began = d.pair ? bot->trajectory().beginSearch(pl, !d.player2, H, d.held, budget, d.other,
                                                                          d.otherHeld, {}, d.level)
                                          : bot->trajectory().beginSearch(pl, true, H, d.held, budget, {}, false, base, d.level);
                if (began) {
                    d.searching = true;
                    m_stats.simulations++;
                } else {
                    d.stage = Decision::Verdict;
                }
            }
        }
        if (d.searching) {
            // One call per slice: called kSearchStep ticks at a time the search was
            // paused and resumed every 200 simulated ticks - a snapshot, a restore,
            // the moving objects put back and carried out again, and the whole game
            // state moved out and deep-copied back in.
            const bool over = bot->trajectory().stepSearch(kSearchStep, m_deadline);
            if (!over) return;  // more next time
            std::vector<TickInput> script;
            const RunResult r = bot->trajectory().finishSearch(script);
            d.searching = false;
            if (d.searchMemoFrom && d.searchMemoFrom == memoStart()) {
                if (m_runMemo.size() >= kMaxRunMemo) m_runMemo.clear();
                RunMemo& m = m_runMemo[d.searchKey.first];
                m = RunMemo{};
                m.check = d.searchKey.second;
                m.script = script;
                m.survived = r.survived;
                m.complete = r.complete;
                m.died = r.died;
                m.dualDeath = r.dualDeath;
            }
            d.restEnd = d.candidates.size();
            addSearchCandidate(d.candidates, d.held, H, r, std::move(script));
            if (d.candidates.size() > d.restEnd) {
                Candidate& c = d.candidates.back();
                d.scratchTrace.clear();
                if ((m_orbBackup || !isTabu(d.tick, c.inputs, d.player2)) &&
                    evaluate(c, H, d.held, &d.scratchTrace) &&
                    (!m_orbBackup || !isTabu(d.tick, c.inputs, d.player2))) {  // (orbs lane: as above)
                    d.tried.push_back(d.candidates.size() - 1);
                    if (d.best < 0 || better(c, d.candidates[(size_t)d.best])) d.best = (int)d.candidates.size() - 1;
                    if (d.best == (int)d.candidates.size() - 1 && !d.scratchTrace.empty()) {
                        d.bestTrace.swap(d.scratchTrace);
                        d.bestTraceFor = d.best;
                        d.bestTraceTick = currentTick();
                    }
                }
            }
            d.stage = Decision::Verdict;
        }
    }

    // 3. Still nothing: the single-change and random ideas (orbs, double
    // clicks, spam) - the search does not try those shapes. Before the
    // search: hundreds of them cost what the search alone costs, and they
    // are what the "ideas" counter counts.
    if (d.stage == Decision::Rest) {
        if (d.restEnd == 0) {
            // Hundreds of ideas, most of which die early: all of them get a
            // look over a fifth of the horizon first (an idea that dies in
            // it would die at the same tick over the whole of it), and only
            // the best few dozen are run over the whole horizon. The bulk of
            // a decision's time was ideas that lasted 900 ticks and lost.
            d.restEnd = d.candidates.size();
            d.restScreenStart = d.next;
            // "keep" first, over the whole horizon: one run, and every idea
            // that does nothing before the tick keep dies at is keep over
            // that stretch and ends the same way (see judge).
            if (d.keep >= (int)d.next && d.keep < (int)d.restEnd && d.keep != (int)d.next) {
                std::swap(d.candidates[d.next], d.candidates[(size_t)d.keep]);
                d.keep = (int)d.next;
            }
            for (size_t i = d.next; i < d.restEnd; i++) {
                if (!d.candidates[i].evaluated && (int)i != d.keep) d.candidates[i].screen = true;
            }
            d.screenHorizon = screenTicks(d.H);
        }
        if (d.screenHorizon > 0) {
            if (!judge(d.restEnd, false)) return;  // more next time
            std::vector<size_t> best;
            for (size_t i = d.restScreenStart; i < d.restEnd; i++) {
                if (d.candidates[i].screen && d.candidates[i].evaluated) best.push_back(i);
            }
            // Hundreds of ideas reach the end of the cheap look and tie
            // there - more of them since the look stopped widening with a
            // repair's horizon - and without a second and a third key which
            // thirty-two go on to the whole horizon is whatever the sort
            // happens to leave.
            // The look only tries the ideas that act inside it. An idea whose
            // first event falls past it is "keep" over the look and takes
            // keep's outcome without being run (the shortcut in judge): it
            // lasted the whole look because keep did, and the reach it was
            // handed is keep's own, taken after up to H ticks - sixteen blocks
            // against the two a screened idea covers in 500 at 2000 TPS. So it
            // beat every idea really run over the look on the reach key, and
            // then on the clicks key as well (it presses nothing inside the
            // window), and all thirty-two whole-horizon places went to scripts
            // that are keep over every tick that gets played. The two kinds are
            // ranked apart and share the places.
            const int look = d.screenHorizon;
            // Hundreds of them reach the end of the look and tie there, and
            // nothing the look measured says which of them lasts past it. One
            // batch on the card runs every tied idea over the whole horizon,
            // as the per-tick script it is, and what comes back breaks those
            // ties below. It approves nothing: every idea still gets its exact
            // run, and with the card off, broken or slow the keys decide
            // exactly as they did before.
            {
                std::vector<size_t> tied;
                for (const size_t i : best) {
                    const Candidate& c = d.candidates[i];
                    if (c.survived >= look && c.card < 0 && !c.inputs.empty()) tied.push_back(i);
                }
                // Only when there are more of them than whole-horizon places
                // to give out - otherwise the order changes nothing and the
                // batch is a round trip for nothing. All of them go in one
                // batch or none of them does (see scoreOnCard): the sorts
                // below compare two ideas by what the card made of them only
                // where it saw both, and a set where it saw some of them is no
                // order for a std::sort.
                if (tied.size() > 32u * (size_t)(1 + std::min(d.level, 3))) scoreOnCard(d, tied);
            }
            // An idea that changes nothing up to and including the tick keep dies at over the
            // whole horizon is keep over the whole horizon too (the full run takes keep's
            // outcome by the same shortcut): a place given to it runs nothing.
            int keepSame = H;
            if (d.keep >= 0) {
                const Candidate& k = d.candidates[(size_t)d.keep];
                if (k.evaluated && !k.screen && !k.inputs.empty() && !k.complete && k.survived < H) keepSame = k.survived + 1;
            }
            std::vector<size_t> acts, later;
            for (const size_t i : best) {
                const Candidate& c = d.candidates[i];
                if (c.firstEvent < 0 || c.firstEvent >= keepSame) continue;
                ((c.firstEvent >= 0 && c.firstEvent < look) ? acts : later).push_back(i);
            }
            std::sort(acts.begin(), acts.end(), [&](size_t a, size_t b) {
                const Candidate& ca = d.candidates[a];
                const Candidate& cb = d.candidates[b];
                if (ca.survived != cb.survived) return ca.survived > cb.survived;
                // As in better(): among ideas that last the whole look a longer
                // reach means a dash orb or a speed portal, and fewest clicks
                // decides those.
                if (ca.survived < look && cb.survived < look && ca.reach != cb.reach) return ca.reach > cb.reach;
                // Tied over the look: the card ran the same script over the whole horizon
                // (only where it ran both of them; an unscored idea is not a worse one).
                if (ca.card >= 0 && cb.card >= 0 && ca.card != cb.card) return ca.card > cb.card;
                return ca.eventsWindow < cb.eventsWindow;
            });
            // Fewest clicks breaks the verdict's ties; it is no guess at what lasts past the look.
            // With the death beyond the look hundreds of ideas tie there, and in click order every
            // double, hold, spam and multi-press random sat behind the single changes. Ideas that
            // last the whole look take turns by kind of click (one change / two / a few / many),
            // calmest first within each kind.
            {
                size_t tied = 0;
                while (tied < acts.size() && d.candidates[acts[tied]].survived >= look) tied++;
                std::vector<size_t> byClass[4];
                for (size_t k = 0; k < tied; k++) {
                    const int e = d.candidates[acts[k]].eventsWindow;
                    byClass[e <= 1 ? 0 : e <= 2 ? 1 : e <= 8 ? 2 : 3].push_back(acts[k]);
                }
                size_t out = 0;
                for (size_t round = 0; out < tied; round++)
                    for (auto& cls : byClass)
                        if (round < cls.size()) acts[out++] = cls[round];
            }
            // Nothing the look measured says anything about these - they all
            // carry keep's own figures - so the one that acts soonest after it,
            // and so soonest before the tick keep dies at, goes first.
            std::sort(later.begin(), later.end(), [&](size_t a, size_t b) {
                const Candidate& ca = d.candidates[a];
                const Candidate& cb = d.candidates[b];
                if (ca.survived != cb.survived) return ca.survived > cb.survived;
                // The card ran these past the look, where they differ (and where it ran both).
                if (ca.card >= 0 && cb.card >= 0 && ca.card != cb.card) return ca.card > cb.card;
                const int fa = ca.firstEvent < 0 ? H : ca.firstEvent;
                const int fb = cb.firstEvent < 0 ? H : cb.firstEvent;
                if (fa != fb) return fa < fb;
                return ca.eventsWindow < cb.eventsWindow;
            });
            best.clear();
            for (size_t a = 0, b = 0; a < acts.size() || b < later.size();) {
                if (a >= acts.size()) {
                    best.push_back(later[b++]);
                    continue;
                }
                if (b >= later.size()) {
                    best.push_back(acts[a++]);
                    continue;
                }
                // Lasting longer still decides; where they lasted the same, one
                // of each in turn, so neither kind shuts the other out of the
                // whole horizon.
                const int sa = d.candidates[acts[a]].survived;
                const int sb = d.candidates[later[b]].survived;
                if (sa > sb) {
                    best.push_back(acts[a++]);
                } else if (sb > sa) {
                    best.push_back(later[b++]);
                } else {
                    best.push_back(acts[a++]);
                    best.push_back(later[b++]);
                }
            }
            const size_t full = std::min<size_t>(best.size(), 32u * (size_t)(1 + std::min(d.level, 3)));  // more at a widened spot
            const size_t at = d.candidates.size();
            for (size_t k = 0; k < full; k++) {
                Candidate again = d.candidates[best[k]];
                again.screen = false;
                again.evaluated = false;
                again.survived = 0;
                again.claimed = -1;
                // GucciBot (2026-11-19, orbs lane): an idea the backup plan put
                // orb clicks in on the first look is judged over the whole
                // horizon from its own script again (the clicks are chosen anew
                // there). Never outside the plan: orbRaw is empty.
                if (!again.orbRaw.empty()) {
                    const int own = again.firstEvent;
                    again.inputs = std::move(again.orbRaw);
                    again.orbRaw.clear();
                    again.orbAt.clear();
                    again.orbFrom = -1;
                    countEvents(again, d.held, d.window);
                    again.firstEvent = own;
                }
                d.candidates.push_back(std::move(again));
            }
            d.screenHorizon = 0;
            d.next = at;
            d.restEnd = d.candidates.size();
        }
        if (!judge(d.restEnd, true)) return;  // more next time
        d.stage = haveFull() ? Decision::Verdict : Decision::Search;
    }

    // ---- Route drives' verdict (step 5), in place of the one below: of the
    // ways that got through, the calmest - fewest fast changes, then fewest
    // changes, then the most room in the band at the gate - that also holds up
    // with every input a tick late as far as its bar (a run per slice, six at
    // most; when none does, the calmest anyway). It is played exactly to its
    // gate, untrimmed: the trim keeps a variant that lives as long, and one that
    // misses the orb or the band would pass that test.
    if (d.stage == Decision::Verdict && d.drivePass) {
        if (!d.passDone) {
            if (d.passers.empty()) {
                for (const size_t i : d.tried)
                    if (drivePasses(d, d.candidates[i])) d.passers.push_back(i);
                // Indices are sorted, never the ideas (see trajectory.cpp's Android rule).
                std::stable_sort(d.passers.begin(), d.passers.end(), [&](size_t a, size_t b) {
                    const Candidate& ca = d.candidates[a];
                    const Candidate& cb = d.candidates[b];
                    if (ca.legFast != cb.legFast) return ca.legFast < cb.legFast;
                    if (ca.legChanges != cb.legChanges) return ca.legChanges < cb.legChanges;
                    return ca.legRoom > cb.legRoom;
                });
            }
            while (d.passAt < d.passers.size() && d.passChecked < 6 && mayWork()) {
                const Candidate& c = d.candidates[d.passers[d.passAt]];
                d.passChecked++;
                if (robust(c, driveBar(d, c), d.held, driveBar(d, c))) {
                    d.passChosen = (int)d.passers[d.passAt];
                    break;
                }
                d.passAt++;
            }
            if (d.passChosen < 0 && d.passAt < d.passers.size() && d.passChecked < 6) return;  // more next time
            d.passDone = true;
        }
        const size_t pick = d.passChosen >= 0 ? (size_t)d.passChosen : d.passers.front();
        const Candidate& chosen = d.candidates[pick];
        if (d.passChosen < 0) {
            m_stats.fragile++;
            log("tick %llu: %s only works to the tick (no way through holds up a tick late); played anyway, as far as "
                "its gate (%d ticks)",
                (unsigned long long)d.tick, chosen.name.c_str(), chosen.gateTicks);
        }
        m_planKnownDeath = UINT64_MAX;
        d.best = (int)pick;
        d.routeCap = chosen.gateTicks;
        // The kept samples are the best idea's by today's order; the drive may
        // have taken another one.
        if (d.bestTraceFor != (int)pick) d.bestTraceTick = UINT64_MAX;
        d.viable = true;
        d.chosen = chosen;
        d.chosenRaw = chosen.inputs;
        d.trimFrom = chosen.survived;
        d.trimComplete = chosen.complete;
        d.forcedCommit = -1;
        d.trimTries = 0;
        d.trimMax = 0;
        d.trimAt = 0;
        d.trimVariant = 0;
        d.trimmed = 0;
        d.chunkTries = 0;
        d.chunkMax = 0;
        d.chunkSize = 0;
        d.chunkAt = 0;
        d.chunkDone = false;
        d.trimWindow = 0;
        d.holdRuns.clear();
        d.holdAt = 0;
        d.holdAll = false;
        d.holdDone = false;
        d.spamDone = false;
        d.handDone = false;
        d.handTries = 0;
        d.handEnd = INT_MAX;
        d.handKept.clear();
        d.holdRepress.clear();
        d.holdRefine = 0;
        d.guideRef.clear();
        d.guideHaveRef = false;
        d.guideKept.clear();
        d.guideTries = 0;
        d.guideDone = false;
        d.stage = Decision::Trim;
    }

    // ---- the verdict: which idea, and whether it is any good
    if (d.stage == Decision::Verdict) {
        const uint64_t tick = d.tick;
        const bool held = d.held;
        const int margin = d.margin;
        std::vector<Candidate>& candidates = d.candidates;
        const Candidate* best = d.best >= 0 ? &candidates[(size_t)d.best] : nullptr;

        // Step R5: back at the decision that left the route on the way to a
        // dead end (see beginBacktrack). The route idea that gets to its gate
        // alive is played there, to the gate, whatever else lasts longer.
        if (d.forceRoute) {
            d.forceRoute = false;  // once: the verdict is picked up again next slice when the check runs on
            const int pick = routeReached(std::min(d.need, d.H));
            if (pick >= 0) {
                d.best = pick;
                best = &candidates[(size_t)pick];
                d.slackChosen = pick;
                d.slackDone = true;
                d.routeForced = true;
                d.routeCap = best->gateTicks;
                m_stats.routeRetaken++;
                log("tick %llu: taking %s here (lasts %d), as far as its gate (%d ticks): leaving the route here led to "
                    "the dead end",
                    (unsigned long long)tick, best->name.c_str(), best->survived, best->gateTicks);
            } else {
                log("tick %llu: no route idea gets to its gate from here after all; deciding as usual",
                    (unsigned long long)tick);
            }
        }

        // No idea at all, or none that lasts even a tick (a plan the game did
        // not follow left the player somewhere already lost): a dead end at
        // this very tick, and the way on is looked for from before it. Not
        // something to play.
        if (!best || best->inputs.empty() || (!best->complete && best->survived <= 1 && !m_repair.active)) {
            if (m_repair.active && tick <= m_repair.floor) {
                // Nothing at all to try at the floor (every idea there is a dead
                // end already remembered): walking back to this same floor asked
                // the same question for ever. The spot widens instead.
                log("tick %llu: nothing to try here (%zu ideas tried) - the floor", (unsigned long long)tick, d.tried.size());
                escalate("every stop down to the floor failed");
                return;
            }
            d.active = false;
            m_pairSecondPass = false;
            m_stats.deadEnds++;
            m_deadEndAt = tick;
            m_deadEndReal = false;
            m_deadEndX = decisionState(d).x;
            // Its kept start goes with it: without this a stop with no kept start
            // after it was gone back to for real with the old one still in use.
            if (m_probe.active) endProbe();
            log("dead end at tick %llu: nothing lasts even a tick from here (%zu ideas tried); going back",
                (unsigned long long)tick, d.tried.size());
            if (!m_ahead.active) {
                // Decided ahead: the plan (verified that far) plays out and the
                // decision at its end, from the real state, sees this dead end
                // (see tick()). Clearing it here also left m_planIndex at 0 for
                // the pending live tick's afterTick(), which indexes the trace
                // by m_planIndex - 1.
                m_plan.clear();
                m_plan2.clear();
                m_planIndex = 0;
            }
            m_phase = Phase::Backtracking;
            return;
        }

        // The real game is never quite the simulation: of the best ideas, take
        // the first that also works with every input a tick late. A plan that
        // only works to the tick dies for real more often than not. (A run
        // per slice: at a high tick rate one run is most of a frame.)
        // A stop of a repair whose best idea is under the bar goes one stop further back
        // whatever the check finds (none lasts longer than the best): running its ties a
        // tick late only renames the idea. The floor still runs it - it picks the try there.
        if (best && !best->complete && !d.slackDone && m_repair.active && tick > m_repair.floor && best->survived < d.need) {
            d.slackChosen = d.best;
            d.slackDone = true;
        }
        if (best && !best->complete && !d.slackDone) {
            if (d.slackOrder.empty() && d.slackAt == 0 && d.slackChecked == 0) {
                d.slackOrder = d.tried;
                std::sort(d.slackOrder.begin(), d.slackOrder.end(),
                          [&](size_t a, size_t b) { return better(candidates[a], candidates[b]); });
                // Never below the bar this verdict is about to apply (d.need), and
                // never further than the best idea itself - a bar of margin/2 ticks
                // less could sit under d.need and hand the verdict an idea that does
                // not get past the spot being repaired. Between the two the check
                // still does its job: an idea within half a margin of the best that
                // survives every input a tick late is preferred to a frame-perfect one.
                d.slackNeeded = best->survived >= H
                                    ? H
                                    : std::min(best->survived,
                                               std::max(std::max(1, d.need), best->survived - std::max(1, margin / 2)));
                d.slackChosen = -1;
                // Step R4: the best idea is the planned route's, so only another
                // of the route's ways through the same gate may take its place.
                // On LIMBO at 1.5% this check swapped the route's idea for an orb
                // spam that lasted longer; the orb led off the route, and the run
                // died at 2% with no way back to the gate it had left.
                d.slackRoute = routeViable(*best);
                if (d.slackRoute)
                    std::erase_if(d.slackOrder, [&](size_t i) { return candidates[i].gateTicks <= 0; });
            }
            // A route idea is the way to its gate and then a steer. When the
            // whole bar does not hold up a tick late, the way to the gate still
            // may: then that is all of it that is played (see routeCap).
            const int gateClear = std::max(2, (int)std::lround(2.0 * std::max(1.0, bot->updater().getTps() / 240.0)));
            while (d.slackAt < d.slackOrder.size() && d.slackChecked < 6 && mayWork()) {
                const size_t idx = d.slackOrder[d.slackAt];
                const Candidate& c = candidates[idx];
                if (c.survived < d.slackNeeded) {  // the rest are worse still
                    d.slackAt = d.slackOrder.size();
                    break;
                }
                d.slackChecked++;
                int lasted = 0;
                if (robust(c, H, held, d.slackNeeded, &lasted)) {
                    d.slackChosen = (int)idx;
                    d.slackAt = d.slackOrder.size();
                    break;
                }
                if (d.slackRoute && c.gateTicks > 0 && lasted >= std::min(d.slackNeeded, c.gateTicks + gateClear)) {
                    d.slackChosen = (int)idx;
                    d.routeCap = c.gateTicks;
                    d.slackAt = d.slackOrder.size();
                    log("tick %llu: %s holds up a tick late only as far as its gate; played that far (%d ticks)",
                        (unsigned long long)tick, c.name.c_str(), c.gateTicks);
                    break;
                }
                d.slackAt++;
            }
            if (d.slackAt < d.slackOrder.size() && d.slackChecked < 6) return;  // more next time
            d.slackDone = true;
        }
        if (best && !best->complete) {
            if (d.slackChosen >= 0 && d.slackChosen != d.best) {
                const Candidate* chosen = &candidates[(size_t)d.slackChosen];
                log("tick %llu: %s only works to the tick (lasts %d), taking %s (lasts %d) instead; %d needed here",
                    (unsigned long long)tick, best->name.c_str(), best->survived, chosen->name.c_str(), chosen->survived,
                    d.need);
                best = chosen;
            } else if (d.slackChosen < 0) {
                m_stats.fragile++;
                if (d.slackRoute) {
                    // None of the route's ways holds up a tick late: its best is
                    // played anyway, as far as its gate. A real death there costs
                    // a respawn and gets the game's word; leaving the route cost
                    // the LIMBO run everything after 1.5%.
                    d.routeCap = best->gateTicks;
                    log("tick %llu: %s only works to the tick (lasts %d); played anyway as far as its gate (%d ticks): it "
                        "is the planned route",
                        (unsigned long long)tick, best->name.c_str(), best->survived, best->gateTicks);
                }
            }
        }

        // While repairing a dead end an idea only counts when it gets past the
        // spot the search died at; otherwise it would die there again (a spot
        // beyond the horizon cannot be seen from here: then the whole horizon
        // is asked for).
        // Settled when the decision was set up, from the horizon and the
        // margin it was set up with (the repaired death stays the bar after
        // the resume too: an idea that does not get past it is not viable,
        // however long it lasts).
        const int need = d.need;
        const bool atFloor = m_repair.active && tick <= m_repair.floor;
        // Clearing the bar is enough. Asking it to last past the margin as
        // well threw the best thing the search ever found away as a dead end
        // (an idea lasting exactly 500 ticks where the margin was 500); the
        // plan of one tick that was the worry is dealt with where the commit
        // length is worked out, not here.
        const bool viable = best && (best->complete || best->survived >= need || d.routeForced);
        // Playing an idea the simulation says dies: up to just before it does.
        int forcedCommit = -1;
        m_planKnownDeath = UINT64_MAX;

        if (!viable) {
            if (m_repair.active) {
                // GucciBot (2026-11-16, pf2 lane; the test switch
                // pf_probe_real): a stop looked at from its kept start, where
                // the start could not put the level's moving objects back where
                // they stood at its tick (the ledger did not reach it: on
                // GRIEF it holds about 67 ticks, and a real death's put-back
                // makes every tick before it unreachable), and every idea dies
                // within a quarter second on an object the copy can't be sure
                // of: that verdict is about where the object stands now, not
                // then. GRIEF's walk back wrote off tick 11103 this way (every
                // idea "lasts 4", killed by a hazard two Move triggers had
                // lowered after the start was kept) where the real game lived
                // 1024 more ticks. Such a stop is gone back to for real and
                // decided from the game's own state; at most
                // kProbeRealPerSpot stops per spot, each once.
                if (absense::probeReal() && m_probe.active && m_probe.tick == tick && best && !best->complete &&
                    !best->killerStatic && (best->killerUid == 0 || m_confirmedKillers.count(best->killerUid) == 0) &&
                    best->survived <= (int)std::lround(kProbeRealSeconds * std::max(1.0, bot->updater().getTps()))) {
                    const Start* kept = startAt(tick);
                    const double tpsP = bot->updater().getTps();
                    Trap* spot = trapAt(m_repair.deathTick, (uint64_t)std::lround(32.0 * std::max(1.0, tpsP / 240.0)));
                    if (kept && kept->sim && !Trajectory::startObjectsExact(*kept->sim) && spot &&
                        (int)spot->probedReal.size() < kProbeRealPerSpot &&
                        std::find(spot->probedReal.begin(), spot->probedReal.end(), tick) == spot->probedReal.end()) {
                        spot->probedReal.push_back(tick);
                        m_stats.probeReal++;
                        log("tick %llu: the kept start says nothing lasts (best %s lasts %d, killer id %d not sure, needed %d) "
                            "but its moving objects are not where they stood then; going back for real to look (%d of %d "
                            "for this spot)",
                            (unsigned long long)tick, best->name.c_str(), best->survived, best->killerId, need,
                            (int)spot->probedReal.size(), kProbeRealPerSpot);
                        d.active = false;
                        m_pairSecondPass = false;
                        m_plan.clear();
                        m_plan2.clear();
                        m_planIndex = 0;
                        endProbe();
                        m_goTo = tick;
                        m_phase = Phase::Backtracking;
                        return;
                    }
                }
                // A killer the game confirmed is final. One the simulation only
                // calls static is final until the spot has widened once: from
                // then on the game is asked at the floor too (kRetriesPerStop a
                // level), because a static killer is exactly where a slightly-off
                // simulation goes unnoticed - the human macro that finishes level
                // 88203501 dies in it at tick 562, and no stop was ever let past.
                const bool certainDeath =
                    best && ((best->killerId != 0 && m_confirmedKillers.count(best->killerUid) != 0) ||
                             (best->killerStatic && d.level == 0));
                // Playing the floor's best idea over and over is a loop that
                // ends nowhere (one log has four whole-level resets in
                // fourteen seconds, all from the same stop). Only so many
                // times per spot, and played into the tick the simulation sees
                // it die in - nothing decided ahead of that - so the game's
                // word can confirm the killer; once they are spent the spot
                // widens (see escalate).
                const double tpsNow = bot->updater().getTps();
                Trap* floorTrap = trapAt(m_repair.deathTick, (uint64_t)std::lround(32.0 * std::max(1.0, tpsNow / 240.0)));
                if (atFloor && best && best->survived > margin && !certainDeath &&
                    (!floorTrap || floorTrap->anyway < kRetriesPerStop)) {
                    // As far back as the limit allows and still no idea that
                    // clearly gets past: play the best one anyway (the real game
                    // does not always agree with the simulation) - it is a
                    // different idea from the ones that failed, thanks to the
                    // memory of dead ends.
                    // Two-player decides this tick twice (once per player): the
                    // try is counted once.
                    if (floorTrap && (!d.pair || d.player2)) floorTrap->anyway++;
                    // Into the death tick, not up to just before it: a plan
                    // that stops a tick short never runs the tick the game
                    // would have disagreed about, so the killer is never
                    // confirmed and the try is spent for nothing.
                    forcedCommit = best->survived + 1;
                    m_planKnownDeath = tick + (uint64_t)std::max(0, best->survived);
                    log("tick %llu is the limit going back; trying %s anyway (lasts %d, needed %d)", (unsigned long long)tick,
                        best->name.c_str(), best->survived, need);
                } else if (atFloor) {
                    // Every stop down to the floor failed. Not the end of the
                    // search: the spot widens and the stops are walked again
                    // (escalate logs what changed). Walking them again as they
                    // were gave the same answer at every stop, four times over,
                    // and then "AbsensePathfinder stopped".
                    log("tick %llu: nothing here either (best %s lasts %d, needed %d) - the floor",
                        (unsigned long long)tick, best ? best->name.c_str() : "-", best ? best->survived : -1, need);
                    escalate("every stop down to the floor failed");
                    return;
                } else {
                    // Nothing here: one stop further back. Logged, or the stop
                    // leaves no trace at all: thirteen of the fifteen stops of
                    // every pass of the orb corridor went through here, so 52
                    // of that run's 67 decisions were invisible and a stop that
                    // nearly made it read exactly like one that died at once.
                    log("tick %llu: nothing here (best %s lasts %d, needed %d); one stop further back",
                        (unsigned long long)tick, best ? best->name.c_str() : "-", best ? best->survived : -1, need);
                    d.active = false;
                    m_pairSecondPass = false;
                    m_plan.clear();
                    m_plan2.clear();
                    m_planIndex = 0;
                    if (m_probe.active) endProbe();
                    m_phase = Phase::Backtracking;
                    return;
                }
            } else if (!best) {
                d.active = false;
                m_pairSecondPass = false;
                m_stats.deadEnds++;
                log("dead end at tick %llu: nothing to try", (unsigned long long)tick);
                if (!m_ahead.active) {  // decided ahead: the plan plays out (see tick())
                    m_plan.clear();
                    m_plan2.clear();
                    m_planIndex = 0;
                }
                m_deadEndAt = tick;
                m_deadEndReal = false;
                m_deadEndX = decisionState(d).x;
                m_phase = Phase::Backtracking;
                return;
            } else if ((best->killerId == 0 || best->killerStatic ||
                        m_confirmedKillers.count(best->killerUid) != 0) &&
                       best->survived > std::max(8, margin / 8)) {
                // Nothing the simulation can name killed it, or what did
                // cannot move - and there is a stretch of safe ticks before
                // the end worth playing at all. A tight corridor is exactly
                // this: every idea finishes on a spike sooner or later, and
                // the best of them still carries the player some way down it.
                // Play the safe part and think again from there, where the
                // look-ahead reaches further along - the player never gets
                // near the spike, because the plan stops short of it and the
                // next decision is made in that gap.
                // The killer used to have to be one the simulation could name
                // and call static; on a level of plain blocks both the game
                // and the simulation destroy the player with no object at all
                // ("P1 hit object 0 at (0.00, 0.00)" in the log), so killerId
                // was 0, killerStatic was false, and this branch could never
                // run: every decision in the orb corridor fell through to
                // "play into the death and let the game speak" and really
                // died there - ticks 1589, 2016 and 2030, three deaths in a
                // hundred milliseconds, and nothing learned from any of them
                // because there was no killer id to confirm. A killer the
                // simulation does name and calls movable still goes the other
                // way: that is the one case where the game is likely to
                // disagree, and it is worth the death to find out.
                // Calling this a dead end is what stopped the UFO corridors:
                // nothing in one ever lasts the half second the bar asks for,
                // so every decision in one went back instead of forward.
                // Short of it by a third of the safe run, and never by more
                // than half a margin, so every decision still plays most of
                // what it found and the last one before the spike stops a few
                // ticks away, where the repair has the whole search to find
                // the way past.
                forcedCommit = std::max(1, best->survived - std::max(1, std::min(margin / 2, best->survived / 3)));
                log("tick %llu: nothing gets past the death at tick %llu (object %d at (%.0f, %.0f)) - so %s is played to %d ticks short of it",
                    (unsigned long long)tick, (unsigned long long)(tick + (uint64_t)std::max(0, best->survived)),
                    best->killerId, best->killerX, best->killerY, best->name.c_str(), best->survived - forcedCommit);
            } else if (best->killerStatic || (best->killerId != 0 && m_confirmedKillers.count(best->killerUid) != 0)) {
                // The simulation sees no way past the spot ahead, the object
                // it dies at cannot move (or the game already confirmed a
                // death at it), and there is no safe stretch to play first:
                // it is right, and playing into it would only kill the
                // player. A dead end here; the way on
                // is looked for from the ticks before it.
                d.active = false;
                m_pairSecondPass = false;
                m_stats.deadEnds++;
                m_deadEndAt = tick + (uint64_t)std::max(0, best->survived);
                m_deadEndReal = false;
                m_deadEndX = best->killerX;
                log("dead end at tick %llu: nothing gets past object %d at (%.0f, %.0f) - the death at tick %llu - and it cannot move; going back",
                    (unsigned long long)tick, best->killerId, best->killerX, best->killerY, (unsigned long long)m_deadEndAt);
                if (!m_ahead.active) {  // decided ahead: the plan plays out (see tick())
                    m_plan.clear();
                    m_plan2.clear();
                    m_planIndex = 0;
                }
                m_phase = Phase::Backtracking;
                return;
            } else {
                // The simulation sees no way past the spot ahead. It can be
                // wrong about that (a block that moves out of the way, a
                // trigger it does not know): the best idea is played into the
                // tick it dies in, and the real game has the last word. A real
                // death there starts the repair, from the real spot; the way
                // on is then looked for from the ticks before it.
                // Into the death tick, not up to just before it: stopping a
                // tick short had the decision at the plan's end find that
                // nothing lasts even a tick and declare a dead end of its own,
                // so the game never spoke and no killer was ever confirmed.
                forcedCommit = best->survived + 1;
                m_planKnownDeath = tick + (uint64_t)std::max(0, best->survived);
                log("tick %llu: the simulation sees no way past tick %llu; playing %s into it to see what the game says",
                    (unsigned long long)tick, (unsigned long long)m_planKnownDeath, best->name.c_str());
            }
        }

        // The kept samples belong to whichever idea was the best while the
        // ideas were judged; the slack check may have taken another one.
        if (d.bestTraceFor != (int)(best - candidates.data())) d.bestTraceTick = UINT64_MAX;
        d.viable = viable;
        d.chosen = *best;
        d.chosenRaw = best->inputs;  // before the trim: what a probe at this tick would generate again
        d.trimFrom = best->survived;
        d.trimComplete = best->complete;
        d.forcedCommit = forcedCommit;
        d.trimTries = 0;
        d.trimMax = 0;
        d.trimAt = 0;
        d.trimVariant = 0;
        d.trimmed = 0;
        d.chunkTries = 0;
        d.chunkMax = 0;
        d.chunkSize = 0;
        d.chunkAt = 0;
        d.chunkDone = false;
        d.trimWindow = 0;
        d.holdRuns.clear();
        d.holdAt = 0;
        d.holdAll = false;
        d.holdDone = false;
        d.spamDone = false;
        d.handDone = false;
        d.handTries = 0;
        d.handEnd = INT_MAX;
        d.handKept.clear();
        d.holdRepress.clear();
        d.holdRefine = 0;
        d.guideRef.clear();
        d.guideHaveRef = false;
        d.guideKept.clear();
        d.guideTries = 0;
        d.guideDone = false;
        d.stage = Decision::Trim;
    }

    // ---- the same path with the clicks it does not need taken out (a wave
    // that zigzags instead of spamming, a cube that does not tap twice). In
    // slices of its own: before, it ran in whatever was left of the frame the
    // verdict fell in - nothing, most of the time, since the ideas are judged
    // right up to the deadline - so plans went out with every click in them.
    // (Not a route drive's: see its verdict. The leg already took the calmest
    // way in.)
    if (d.stage == Decision::Trim && !d.drivePass) {
        if (!trimStep(d)) return;  // more next time
        if (d.trimmed > 0) m_stats.clicksDropped += (uint64_t)d.trimmed;
    }
    // Only a decision that has been through the verdict and the trim is
    // committed. A stage that hands on to one whose block is above it in
    // this function (the ordinary ideas to the search) is picked up by the
    // next call; falling through here committed an empty idea.
    if (d.stage != Decision::Trim) return;

    // ---- two-player mode: player 1 decided, now player 2 (with this choice fixed)
    if (d.pair && !d.player2) {
        m_pairChosen1 = d.chosen.inputs;
        m_pairHeld1 = d.held;
        m_pairSurvived1 = d.chosen.survived;
        m_pairComplete1 = d.chosen.complete;
        m_pairForced1 = d.forcedCommit;
        m_pairKnownDeath1 = m_planKnownDeath;
        m_pairName1 = d.chosen.name;
        if (d.trimmed > 0) {}  // already counted
        logSlowDecision(d, sliceBucket, secondsSince(sliceStart));
        d.active = false;
        m_pairSecondPass = true;
        return;  // the next slice starts player 2's decision
    }

    // ---- commit
    const uint64_t tick = d.tick;
    const bool held = d.pair ? m_pairHeld1 : d.held;  // player 1's button
    const int K = d.K;
    const int margin = d.margin;
    const double tps = bot->updater().getTps();
    const Candidate* best = &d.chosen;
    int forcedCommit = d.forcedCommit;
    const int dropped = d.trimmed;
    const size_t triedCount = d.tried.size();
    const size_t ideaCount = d.candidates.size();
    const bool pair = d.pair;
    d.active = false;  // the decision is made
    m_pairSecondPass = false;

    // Step R5: what this decision did about the route, for a dead end further
    // on to come back to. Read before anything below moves the start on
    // (decisionState reads a probe's or a decided-ahead start).
    if (!pair && d.routeIdeas) {
        RouteChoice rc;
        rc.tick = tick;
        rc.x = decisionState(d).x;
        rc.gateX = d.routeGateX;
        rc.horizon = d.H;
        for (const size_t i : d.tried) {
            const Candidate& c = d.candidates[i];
            if (c.gateTicks > 0 && c.evaluated && c.survived >= c.gateTicks) {
                rc.reached = true;
                rc.routeSurvived = std::max(rc.routeSurvived, c.survived);
            }
        }
        rc.taken = best->gateTicks > 0;
        noteRouteChoice(rc);
    }

    // Made whether or not the memory is on: confirmLessons only touches the
    // memory when it is.
    // A plan the simulation already knows dies (a forced commit, or the best
    // idea played anyway at the floor) is not a way past anything, so there
    // is nothing to learn from it.
    if (!pair && d.viable && forcedCommit <= 0) {
        const bool learning = SLSettings::get()->pathfinder.learn && absense::memory::Store::get().isOpen();
        // Learned only once the real game has got as far as this idea was
        // judged to last (see confirmLessons).
        Lesson lesson;
        lesson.decidedAt = tick;
        lesson.confirmAt = tick + (uint64_t)std::max(1, std::min(best->survived, d.H));
        lesson.situation = d.situation;
        lesson.name = best->name;
        lesson.memoryIndex = best->memoryIndex;
        if (learning && best->memoryIndex < 0 && d.hard && best->survived > 0) {
            lesson.state = decisionState(d);
            lesson.inputs = best->inputs;
            lesson.lasted = best->survived;
        }
        if (m_probe.active) {
            // Decided from a kept start: the game goes back there first, and
            // the restore drops every lesson past that tick - this one is
            // filed there instead, once its plan is about to be played.
            m_probe.lesson = std::move(lesson);
            m_probe.hasLesson = true;
        } else {
            m_lessons.push_back(std::move(lesson));
        }
    }

    // In two-player mode the pair lasts as long as the shorter of the two.
    int survived = best->survived;
    bool complete = best->complete;
    std::string name = best->name;
    if (pair) {
        survived = std::min(survived, m_pairSurvived1);
        complete = complete && m_pairComplete1;
        name = "P1 " + m_pairName1 + " + P2 " + best->name;
        if (m_pairForced1 > 0) forcedCommit = forcedCommit > 0 ? std::min(forcedCommit, m_pairForced1) : m_pairForced1;
        if (m_pairKnownDeath1 != UINT64_MAX) m_planKnownDeath = std::min(m_planKnownDeath, m_pairKnownDeath1);
    }

    // Never a plan of one or two ticks: the decision a tick later sees the
    // same thing and costs the same again. An idea that only just gets past
    // still plays a sixth of what it is known to last (and is thought about
    // again on the way), instead of being thrown away as a dead end.
    int commit = complete ? std::max(1, survived)
                          : std::max(std::max(1, survived / 6), std::min(K, survived - margin));
    if (!complete && SLSettings::get()->pathfinder.smooth && survived >= H) {
        // Realtime: a plan that lasts the whole horizon is played for two
        // thirds of it, so there are half as many decisions. This was made
        // for deciding ahead (the next decision made meanwhile, from a start
        // the simulation carries to its end); with that off (pf_no_ahead,
        // the default since build -h) the game waits at each plan's end
        // instead, and the longer plan halves those waits.
        commit = std::max(commit, std::min((2 * H) / 3, survived - margin));
    }
    const bool flying = m_probe.active ? (m_probe.flying || (m_probe.pair && m_probe.flying2))
                                       : ((pl->m_player1 && (pl->m_player1->m_isDart || pl->m_player1->m_isShip ||
                                                             pl->m_player1->m_isBird || pl->m_player1->m_isSwing)) ||
                                          (pair && pl->m_player2 && (pl->m_player2->m_isDart || pl->m_player2->m_isShip ||
                                                                     pl->m_player2->m_isBird || pl->m_player2->m_isSwing)));
    if (!complete && flying) {
        // The flying kinds drift from the simulation sooner: think again more often.
        commit = std::max(1, std::min(commit, (int)std::lround(120.0 * std::max(1.0, tps / 240.0))));
    }
    // A repair's try into the death (forcedCommit past what the idea lasts) is
    // played to the death tick in one go. Cut at K it stopped short ("trying
    // release 25 at 9 anyway (lasts 529)" then "committing 192" at 144 TPS),
    // the decision on the way was no longer the repair's, and the game never
    // had its word. Everything else is thought about again on the way.
    if (forcedCommit > 0) {
        commit = (m_repair.active && forcedCommit > survived) ? forcedCommit : std::min(forcedCommit, std::max(1, K));
    }
    // Step R4: a route idea that only holds up a tick late as far as its gate
    // (or not at all, played because it is the route's) is played to the gate,
    // and the next decision is made there.
    // Step R5: the route taken where a dead end came back to is played all the
    // way to its gate, so the next decision cannot leave it again right there.
    // Step 5 (Route drives): a drive's way is played exactly to the gate
    // crossing, whatever the kind of player - the next decision is about the
    // gate after it, made from the crossing (ahead of it while this plays,
    // unless the plan changes the kind of player).
    if (d.drivePass && !complete) {
        commit = std::max(1, d.routeCap);
    } else if (d.routeForced && !complete) {
        commit = std::max(1, d.routeCap);
    } else if (d.routeCap > 0 && !complete && forcedCommit <= 0) {
        commit = std::max(1, std::min(commit, d.routeCap));
    }
    // What this tick really played, before the trim: a stop walked back to
    // here forbids this idea, and a fresh one generated there is compared
    // against it as it was generated.
    if (!pair) m_played[tick] = Tabu{commit, hashPrefix(d.chosenRaw, commit)};
    // The verified rest of the script, for the next decision to start from.
    // The object itself, not its kind: one plain spike the game confirmed made
    // every spike of the level certain death, the moving ones included.
    m_planKiller = (forcedCommit > 0 && best->killerId != 0) ? best->killerUid : 0;
    if (!pair && (int)best->inputs.size() > commit && forcedCommit <= 0) {
        m_planTail.assign(best->inputs.begin() + commit, best->inputs.end());
        m_planTailTick = tick + (uint64_t)commit;
    } else {
        m_planTail.clear();
        m_planTailTick = UINT64_MAX;
    }
    std::vector<TickInput> plan, plan2;
    if (pair) {
        plan.assign(m_pairChosen1.begin(), m_pairChosen1.begin() + std::min<size_t>((size_t)commit, m_pairChosen1.size()));
        plan2.assign(best->inputs.begin(), best->inputs.begin() + std::min<size_t>((size_t)commit, best->inputs.size()));
    } else {
        plan.assign(best->inputs.begin(), best->inputs.begin() + std::min<size_t>((size_t)commit, best->inputs.size()));
    }
    if (plan.empty()) {
        // Nothing to play: a dead end here rather than a decision that plays
        // nothing and is made again at once.
        log("tick %llu: %s has nothing to play; a dead end here", (unsigned long long)tick, name.c_str());
        pauseLive();
        cancelAhead();
        m_stats.deadEnds++;
        m_deadEndAt = tick;
        m_deadEndReal = false;
        m_deadEndX = decisionState(d).x;
        m_plan.clear();
        m_plan2.clear();
        m_planIndex = 0;
        m_phase = Phase::Backtracking;
        return;
    }
    // What the simulation expects of this plan, so the real game can be
    // checked against it while it is played.
    std::vector<TraceSample> trace;
    if (pair) {
        (void)Bot::get()->trajectory().run(pl, true, plan, (int)plan.size(), held, &trace, plan2, d.held, true);
    } else if (d.bestTraceTick == currentTick() && d.bestTrace.size() >= plan.size()) {
        // The winning run's own samples: the same start, the same script and
        // the same tick of the game, so the same path - one whole-horizon run
        // saved. Only with the game where it was: a run places the moving
        // objects for the tick it is made at, and a decision made ahead is
        // made while the plan plays (see bestTraceTick).
        trace.assign(d.bestTrace.begin(), d.bestTrace.begin() + (std::ptrdiff_t)plan.size());
    } else {
        (void)Bot::get()->trajectory().run(pl, true, plan, (int)plan.size(), held, &trace);
    }
    const bool ahead = m_ahead.active;
    if (ahead) {
        // Decided about where the plan ends while it was playing: on the end
        // of it (the trace's ticks count from the start of the whole plan).
        const int base = (int)m_plan.size();
        for (TraceSample& sample : trace) sample.tick += base;
        // GucciBot (2026-10-24): the trace and the plan stay tick for tick,
        // since every tick of an appended plan is checked now (afterTick): a
        // trace shorter than its plan (a run that ended early) is filled out
        // with samples of tick 0, which the check passes over, and the new
        // samples land on their own ticks.
        if (m_planTrace.size() != (size_t)base) m_planTrace.resize((size_t)base, TraceSample{});
        m_plan.insert(m_plan.end(), plan.begin(), plan.end());
        if (!plan2.empty()) {
            m_plan2.resize(m_plan.size() - plan.size(), TickInput{0, m_pairHeld1});
            m_plan2.insert(m_plan2.end(), plan2.begin(), plan2.end());
        }
        m_planTrace.insert(m_planTrace.end(), trace.begin(), trace.end());
        m_stats.aheadDecisions++;
        m_ahead = Ahead{};
        Bot::get()->trajectory().useStart(nullptr);
    } else {
        m_plan = std::move(plan);
        m_plan2 = std::move(plan2);
        m_planIndex = 0;
        m_planTrace = std::move(trace);
        m_aheadFailed = false;
        m_aheadWait = AheadWait{};  // a plan of its own: its end is tried afresh
        // GucciBot (2026-10-24): only a decision made from the real game holds
        // the drift check off for a few ticks (afterTick); one made ahead is
        // about a tick still to come, and the plan in front of it is checked
        // tick by tick as it plays.
        m_lastReplanTick = tick;
    }
    m_planMadeAt = tick;

    // Step 5: the route drive's line for this decision - the gate, the option,
    // how its way was found and how calm it is, and what is played.
    if (d.drivePass && best->driveOption >= 0 && (size_t)best->driveOption < d.driveOptions.size()) {
        m_stats.driveDecisions++;
        const Decision::DriveOption& o = d.driveOptions[(size_t)best->driveOption];
        if (!complete) {
            m_driveCrossTick = tick + (uint64_t)commit;
            m_driveCrossX = o.x;
        }
        devlog::log(devlog::Cat::AbsensePathfinder,
                    fmt::format("tick {}: route: {}: leg by search (option {} of {}{}), {} input change{} ({} fast), "
                                "lives {}{} ticks past the gate ({} needed){}; playing {} ticks{}",
                                tick, o.text, best->driveOption + 1, d.driveOptions.size(),
                                o.legStats.empty() ? std::string() : "; " + o.legStats, best->legChanges,
                                best->legChanges == 1 ? "" : "s", best->legFast, best->survived >= H ? ">=" : "",
                                best->survived - best->gateTicks, driveBar(d, *best) - best->gateTicks,
                                d.passChosen >= 0 ? ", holds up a tick late" : ", only to the tick", commit,
                                ahead ? " (decided ahead)" : ""));
    }
    // GucciBot (2026-11-19, orbs lane): the backup plan's orb clicks this
    // decision plays - the ones the trim left in, inside what is committed.
    // (Two-player mode: player 2's, whose decision this is.)
    if (!best->orbAt.empty()) {
        std::string at;
        int clicks = 0;
        for (const int t : best->orbAt) {
            if (t < 0 || t >= commit || (size_t)t >= best->inputs.size() || best->inputs[(size_t)t].presses == 0)
                continue;
            clicks++;
            at += fmt::format("{}{}", at.empty() ? "" : ", ", tick + (uint64_t)t);
        }
        if (clicks > 0) {
            m_stats.orbPlayed++;
            if (m_stats.orbPlayed <= kOrbPlayedLines)
                log("tick %llu: backup plan: %s clicks %d orb%s it touches (at tick%s %s); it lasts %s%d ticks, %d "
                    "without the clicks",
                    (unsigned long long)tick, name.c_str(), clicks, clicks == 1 ? "" : "s", clicks == 1 ? "" : "s",
                    at.c_str(), survived >= H ? ">=" : "", survived, best->orbFrom);
        }
    }
    if (name.rfind("route", 0) == 0) m_stats.routeWins++;
    char buf[200];
    std::snprintf(buf, sizeof(buf), "tick %llu: %s (lasts %s%d ticks), committing %d%s%s", (unsigned long long)tick,
                  name.c_str(), survived >= H ? ">=" : "", survived, commit,
                  m_repair.active ? " [repair]" : "", dropped > 0 ? " [fewer clicks]" : "");
    logSlowDecision(d, sliceBucket, secondsSince(sliceStart));
    if (m_probe.active) {
        // Found from a kept start: now the game goes back there for real,
        // and the plan is played once it has (see finishRestore).
        log("%s [%zu of %zu ideas tried] - going back there", buf, triedCount, ideaCount);
        m_probe.found = true;
        m_probe.plan = m_plan;
        m_probe.plan2 = m_plan2;
        m_probe.trace = m_planTrace;
        m_probe.decision = buf;
        m_probe.knownDeath = m_planKnownDeath;  // the restore would forget it (see finishRestore)
        m_plan.clear();
        m_plan2.clear();
        m_planIndex = 0;
        m_planTrace.clear();
        endProbe();
        m_goTo = m_probe.tick;
        m_phase = Phase::Backtracking;
        return;
    }
    m_stats.lastDecision = buf;
    log("%s [%zu of %zu ideas tried]%s", buf, triedCount, ideaCount, ahead ? " (ahead)" : "");
    endFreeze("this decision");  // if the game was waiting for it (it plays again below)
    if (m_repair.active) resumeFrom(tick);
    m_phase = Phase::Committing;
    // Realtime: the game plays the plan on its own clock from here.
    if (SLSettings::get()->pathfinder.smooth && !m_live && m_planIndex < m_plan.size()) goLive();
}

// GucciBot (2026-11-18, pffix lane): the frame's ticks ran on past `from`
// with no bookkeeping of their own, and there was no stored frame to go back
// to, so the search decides from where the game is. A death the game was kept
// from dealing in those ticks (onWouldDie still has it: nothing reset it) is
// on the path now, like one afterTick finds and nothing goes back before.
void AbsensePathfinder::noteRunOnDeath(uint64_t from) {
    if (!m_wouldDie) return;
    // The earliest tick it can have been (the first tick run on): going back
    // to before it is what clears it, so earlier is the safe side.
    // GucciBot (2026-11-18, pfharden lane): no earlier than the frame counter
    // the first of those deaths read, though. The counter goes up at the
    // settled point after a tick's physics (tickSettledWork), so a death in
    // tick T's step reads T, one less than afterTick's label for it (T + 1),
    // and one GD deals between two ticks reads T + 1, exactly that label.
    // Either way the mark is never later than the death's own label, so a
    // restore that clears it has really gone back before the death; with
    // from + 1 alone, a run-on death at from + 3 kept a restore to from + 2,
    // which plays that death's tick again, from clearing it.
    const uint64_t at = std::max(from + 1, m_wouldDieFirstTick);
    if (at >= m_deathKept) return;
    m_deathKept = at;
    log("tick %llu: the ticks run on past %llu with no bookkeeping died, and there was nothing to go back to; "
        "deciding from here",
        (unsigned long long)at, (unsigned long long)from);
}

void AbsensePathfinder::goLive() {
    if (m_live) return;
    m_live = true;
    m_livePending = false;
    m_liveNextTick = currentTick();  // the tick about to run, as commitTick sees it
    m_pauseAt = UINT64_MAX;
    Bot::get()->updater().setPaused(false);
}

void AbsensePathfinder::pauseLive() {
    if (!m_live) return;
    m_live = false;
    Bot::get()->updater().setPaused(true);
    // The last tick's bookkeeping (its physics is done: this runs between frames).
    if (m_livePending) {
        m_livePending = false;
        (void)afterTick(m_liveTick, m_liveIn, m_liveIn2);
    }
}

// GucciBot (2026-12-27): GD's end animation has the player, so the level is
// beaten. The search used to play on through it, as if nothing had happened, and
// went back a few ticks whenever the real path left the simulated one or a plan
// ran out. A state put back from inside the animation has the player locked just
// before the spot that starts it, so GD doesn't start it again: only what was
// left of the first one, still running on the player, finished the level. With a
// mod that stops the player's actions at a reset nothing did, and the player
// stood before the end wall for good ("pathfinder stuck before the end wall",
// DenisGMD). So nothing is decided, played or put back from here on, and the
// game runs until GD is done with it (tick, at its top).
void AbsensePathfinder::beginFinish() {
    // The last live tick's bookkeeping first. If the player died on that very
    // tick, a macro of this path dies there too: the search goes back from it.
    pauseLive();
    if (m_phase == Phase::Backtracking) return;
    cancelAhead();
    auto& traj = Bot::get()->trajectory();
    if (m_decision.searching && traj.searching()) {
        std::vector<TickInput> dropped;
        (void)traj.finishSearch(dropped);
    }
    if (m_decision.routeLeg) {
        if (auto* inner = traj.unsafeInner(); inner && inner->legActive()) (void)inner->finishLeg();
    }
    m_decision = Decision{};
    if (m_probe.active) endProbe();
    traj.useStart(nullptr);
    endFreeze("the level's end");
    m_plan.clear();
    m_plan2.clear();
    m_planIndex = 0;
    m_planTrace.clear();
    m_pauseAt = UINT64_MAX;
    m_goTo = UINT64_MAX;
    m_wouldDie = false;
    noteProgress();
    rememberBest();
    log("tick %llu: the level is beaten; GD's end animation plays out", (unsigned long long)currentTick());
    m_endAnimSince = std::chrono::steady_clock::now();
    m_phase = Phase::Finishing;
    Bot::get()->updater().setPaused(false);
}

void AbsensePathfinder::cancelAhead() {
    if (!m_ahead.active) return;
    auto* bot = Bot::get();
    if (m_decision.searching && bot->trajectory().searching()) {
        std::vector<TickInput> dropped;
        (void)bot->trajectory().finishSearch(dropped);
    }
    if (m_decision.routeLeg) {
        if (auto* traj = bot->trajectory().unsafeInner(); traj && traj->legActive()) (void)traj->finishLeg();
    }
    m_decision = Decision{};
    m_pairSecondPass = false;
    m_ahead = Ahead{};
    bot->trajectory().useStart(nullptr);
}

// The next decision is about where the plan ends, made while the plan is
// still playing: the simulation carries the kept start of this tick to the
// end of the plan, and the decision is made from there like a probe.
void AbsensePathfinder::beginAhead() {
    if (m_ahead.active || m_probe.active) return;
    if (absense::noAhead()) return;  // the test switch pf_no_ahead
    // A plan played into a death the simulation is not sure about is there
    // to let the real game speak: nothing to decide ahead of it. And once
    // a decision about this plan's end found nothing, the plan plays out
    // and the real state decides (deciding again from here made the same
    // plan again, four ticks at a time, for ever).
    if (m_planKnownDeath != UINT64_MAX || m_aheadFailed) return;
    auto* pl = PlayLayer::get();
    if (!pl) return;
    if (separateNow()) return;  // two-player mode decides from the real state
    // Between frames the last live tick's bookkeeping has not run yet (it runs
    // when the next tick asks for its input), so the start of the tick after
    // it is not kept: carry from the pending tick's own start, with its input
    // in front of the rest of the plan. Looking for the start that does not
    // exist yet is why almost no plan ever got a decision made ahead of it.
    const bool pending = m_livePending;
    const uint64_t from = pending ? m_liveTick : m_liveNextTick;
    const size_t at = pending ? m_planIndex - 1 : m_planIndex;
    if (at >= m_plan.size()) return;
    const Start* now = startAt(from);
    if (!now || !now->sim) return;
    // GucciBot (2026-10-23): refused already for this same plan end (below),
    // and the live player is still not the kind it ends in: the same run would
    // only be refused again. Run every frame, it held Deadlocked at half speed
    // for 4-15 s before every portal (about 75 s of one run) with nothing being
    // decided. The try comes back the frame the player is that kind, as it
    // always did, and now and then before, in case a run from where the player
    // is by then ends as another kind. (Not for a plan that dies before its
    // end: from a later start it may well not, and holding that try back would
    // move the start the decision ahead is made from.)
    const uint64_t end = from + (uint64_t)(m_plan.size() - at);
    if (m_aheadWait.end == end && m_aheadWait.replan == m_planMadeAt && from < m_aheadWait.retryAt &&
        (Trajectory::startState(*now->sim).mode != m_aheadWait.mode ||
         (m_aheadWait.mode2 >= 0 && Trajectory::startState(*now->sim, true).mode != m_aheadWait.mode2)))
        return;
    std::span<const TickInput> rest(m_plan.data() + at, m_plan.size() - at);
    std::span<const TickInput> rest2;
    if (at < m_plan2.size()) rest2 = std::span<const TickInput>(m_plan2.data() + at, m_plan2.size() - at);
    auto future = Bot::get()->trajectory().advanceStart(pl, now->sim, rest, rest2);
    if (!future) return;  // the plan dies before its end: that death comes first
    // A plan that changes the player's kind leaves a start the simulation
    // judges wrongly: every ahead decision in the logs whose plan crossed a
    // portal was settled on a copy at floor level and the game left the
    // appended plan eight ticks later by some 550 units, while the one that
    // stayed in one kind was followed for 153 ticks. Such a plan plays out and
    // the decision at its end is made from the real state.
    const int endMode = Trajectory::startState(*future).mode;
    const int endMode2 = Trajectory::startCount(*future) == 2 ? Trajectory::startState(*future, true).mode : -1;
    if (Trajectory::startState(*now->sim).mode != endMode ||
        (endMode2 >= 0 && Trajectory::startState(*now->sim, true).mode != endMode2)) {
        // Remembered (see above), and logged once a plan end.
        const bool fresh = m_aheadWait.end != end || m_aheadWait.replan != m_planMadeAt;
        const uint64_t every = (uint64_t)std::lround(60.0 * std::max(1.0, Bot::get()->updater().getTps() / 240.0));
        m_aheadWait = {end, m_planMadeAt, from + std::max<uint64_t>(every, rest.size() / 4), endMode, endMode2};
        if (fresh) {
            static constexpr const char* kKinds[] = {"cube", "ship", "ball", "UFO", "wave", "robot", "spider", "swing"};
            auto kind = [](int mode) { return mode >= 0 && mode < 8 ? kKinds[mode] : "?"; };
            const bool second = Trajectory::startState(*now->sim).mode == endMode;  // it is player 2 that changes
            log("tick %llu: the plan ends at tick %llu as a %s while %s is a %s: the decision about its end waits for "
                "the portal",
                (unsigned long long)from, (unsigned long long)end, kind(second ? endMode2 : endMode),
                second ? "player 2" : "the player", kind(Trajectory::startState(*now->sim, second).mode));
        }
        return;
    }
    m_ahead.active = true;
    m_ahead.tick = from + rest.size();
    m_ahead.start = future;
    m_ahead.held = Trajectory::startHeld(*future);
    m_ahead.flying = Trajectory::startFlying(*future);
    m_ahead.pair = Trajectory::startCount(*future) == 2 && pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode;
    m_ahead.held2 = Trajectory::startHeld2(*future);
    m_ahead.flying2 = Trajectory::startFlying2(*future);
    Bot::get()->trajectory().useStart(future);
    m_decision = Decision{};
    m_pairSecondPass = false;
}

bool AbsensePathfinder::rewindTo(uint64_t target) {
    auto* bot = Bot::get();
    auto& pf = bot->practiceFix();
    int stored = -1;
    for (int i = (int)pf.m_storedFrames.size() - 1; i >= 0; i--) {
        const uint64_t f = pf.m_storedFrames[(size_t)i].frame;
        if (f <= target && f >= m_stats.startTick) {
            stored = i;
            break;
        }
    }
    if (stored < 0) return false;
    if (currentTick() >= m_stats.bestTick) rememberBest();
    // The rest of the plan from the tick being gone back to stays an idea (the
    // stepped path keeps it in m_plan; the restore clears that, and the
    // decision afterwards had to find the same way again from nothing).
    if (m_planIndex < m_plan.size() && m_liveNextTick == target && m_plan2.empty()) {
        m_planTail.assign(m_plan.begin() + (std::ptrdiff_t)m_planIndex, m_plan.end());
        m_planTailTick = target;
    }
    m_backtrackTarget = pf.m_storedFrames[(size_t)stored].frame;
    m_restepTo = target;
    m_expectReset = true;
    m_restorePending = true;
    m_restepping = false;
    m_wouldDie = false;
    bot->updater().backwardsStep((int)(pf.m_storedFrames.size() - (size_t)stored));
    m_phase = Phase::Restoring;
    return true;
}

// Realtime hooks. The game asks for a tick's input at the start of the
// tick; the previous tick's bookkeeping is done right then, when its
// physics is final - so it does not matter where in a tick the frame
// counter advances (doing it on the counter put every plan a tick off its
// own trace, and the search thought again every 8 ticks).
void AbsensePathfinder::liveInput() {
    // GD's end animation: a click made meanwhile is no part of the path found.
    if (m_phase == Phase::Finishing) {
        if (auto* pl = PlayLayer::get()) pl->m_queuedButtons.clear();
        return;
    }
    if (!m_live) return;
    auto* pl = PlayLayer::get();
    if (!pl) return;
    if (m_livePending) {
        m_livePending = false;
        const auto t0 = std::chrono::steady_clock::now();
        (void)afterTick(m_liveTick, m_liveIn, m_liveIn2);
        m_stats.secondsReal += secondsSince(t0);
        if (!m_live) return;  // it died, or drifted: the game is stopped
    }
    if (m_phase != Phase::Committing) return;
    if (m_planIndex >= m_plan.size()) {
        // The plan ran out before the next decision was ready: the game
        // waits. This tick and the frame's remaining ticks still run, with no
        // bookkeeping of their own: back to exactly here before deciding (see
        // the m_pauseAt check in tick()), whether or not a decision about the
        // plan's end is in progress. Without it the decision was made one or
        // two ticks past the end, the verified rest no longer fitted the tick
        // it was about, and the ticks in between were replayed as a release
        // the game never made.
        m_pauseAt = m_liveNextTick;
        pauseLive();
        beginFreeze();
        m_phase = Phase::Deciding;
        return;
    }
    const uint64_t tick = m_liveNextTick++;
    const TickInput in = m_plan[m_planIndex];
    const bool twoPlayer = m_planIndex < m_plan2.size() && separateNow();
    const TickInput in2 = twoPlayer ? m_plan2[m_planIndex] : TickInput{0, playerHeld(true)};
    m_planIndex++;
    applyInput(in);
    if (twoPlayer) applyInput(in2, true);
    m_wouldDie = false;
    m_liveTick = tick;
    m_liveIn = in;
    m_liveIn2 = in2;
    m_livePending = true;
}

void AbsensePathfinder::afterLiveTick() {
    // Nothing here any more: see liveInput().
}

// GucciBot (2026-10-23): the plan ran out before the decision about its end
// was made, and the game waits for it - a freeze. Counted here and logged when
// it ends (endFreeze), with what was being decided when the game stopped.
// Four Deadlocked runs froze 127 times for 206 s, up to 14 s at once, and the
// log had nothing to say which decisions the game was waiting on.
void AbsensePathfinder::beginFreeze() {
    m_stats.freezes++;
    m_freeze = Freeze{};
    m_freeze.on = true;
    m_freeze.at = std::chrono::steady_clock::now();
    m_freeze.tick = m_liveNextTick;
    m_freeze.begun = m_ahead.active;
    if (m_freeze.begun) {
        m_freeze.stage = m_decision.stage;
        m_freeze.into = m_decision.active ? secondsSince(m_decision.began) : 0.0;  // (begun, not set up yet)
    } else {
        // What kept beginAhead from starting one.
        const bool portal = m_aheadWait.end == m_liveNextTick && m_aheadWait.replan == m_planMadeAt;
        m_freeze.why = m_aheadFailed                        ? "the decision ahead of it found a dead end"
                       : m_planKnownDeath != UINT64_MAX     ? "the plan was played into a death, for the game's word"
                       : separateNow()                      ? "two-player mode decides from the real state"
                       : portal                             ? "the plan ends past a portal, as another kind of player"
                       : absense::noAhead()                 ? "deciding ahead is off (pf_no_ahead, the default since build -h)"
                                                            : "none could begin";
    }
}

// GucciBot (2026-10-23): the game has stopped waiting (see beginFreeze). One
// line a freeze: how long, where, what was being decided when the game
// stopped, and what kind of decision it waited for - flying or not (its own
// start's kind), hard or not (it needed more than the cheap ideas), and a
// route drive's or not.
void AbsensePathfinder::endFreeze(const char* what) {
    if (!m_freeze.on) return;
    m_freeze.on = false;
    const double waited = secondsSince(m_freeze.at);
    m_stats.freezeSeconds += waited;
    const Decision& d = m_decision;
    auto stageName = [](Decision::Stage s) -> const char* {
        switch (s) {
            case Decision::Route: return "its route legs";
            case Decision::Steers: return "the steered ideas";
            case Decision::Gpu: return "the card";
            case Decision::GpuFull: return "the card's best";
            case Decision::Search: return "the search";
            case Decision::Rest: return "the other ideas";
            case Decision::Verdict: return "the verdict";
            case Decision::Trim: return "the trim";
        }
        return "?";
    };
    char ahead[160];
    if (m_freeze.begun) {
        std::snprintf(ahead, sizeof(ahead), "begun ahead %.2f s before the plan ran out, at %s then", m_freeze.into,
                      stageName(m_freeze.stage));
    } else {
        std::snprintf(ahead, sizeof(ahead), "nothing decided ahead: %s", m_freeze.why);
    }
    log("tick %llu: the game waited %.2f s for %s (%s); %s, %s%s", (unsigned long long)m_freeze.tick, waited, what,
        ahead, d.flying ? "flying" : "on the ground", d.hard ? "hard" : "not hard",
        d.drivePass ? ", a route drive" : d.drives ? ", a route drive today's engine decided" : "");
}

void AbsensePathfinder::giveUp(const std::string& reason) {
    pauseLive();
    cancelAhead();
    absense::modal::info({.title = "AbsensePathfinder stopped", .message = reason});
    stop(reason);
}

// GucciBot (2026-11-19, orbs lane): the stuck rule's backup plan (see
// kOrbContacts). Where tick()'s stuck rule would end the run - the first time
// in a run, and never on the 60-minute backstop - the search's look-ahead
// starts clicking the orbs its copy touches (evaluateOrbs) for the rest of the
// run, the stuck rule's count starts over, and the search goes back to where
// the route can still change, through the walk back it already has:
//  - a walk back from a dead end under way (the game standing at the dead end,
//    the stops looked at from kept starts): it starts again from its first
//    stop, so every stop down to its floor - as far back as the walk reaches at
//    the spot's level, up to ten seconds before the dead end - is decided again
//    with the clicks. The stuck route's mistake on Deadlocked is a jump 0.4 to
//    1.5 s before its dead end, and more than one input has to change;
//  - a dead end just found (the last live tick's bookkeeping, or a verdict)
//    with no walk under way: its walk begins as it would, with the clicks;
//  - anywhere else (a stop gone back to for real, a resumed path on its way to
//    the spot): the decision is made again from the tick the game is at, and
//    every decision after it has the clicks (a dead end on the way walks back
//    with them).
// What failed here before does not stop an idea from being judged again: the
// run memo keeps the plan's runs apart (evaluateOrbs), the tabu is asked of an
// idea with its clicks in it (decide), and the floor's tries "anyway" start
// over. The stuck rule's own count starts over (the work rule's decisions, or
// with pf_stuck_work off its five minutes); the 60-minute backstop keeps
// counting, so it bounds the backup plan too. Until this runs, nothing in any
// decision differs from a run without it (m_orbBackup).
void AbsensePathfinder::engageOrbBackup(const std::string& why) {
    auto* bot = Bot::get();
    // The last live tick's bookkeeping first: it may find a death or a drift.
    pauseLive();
    cancelAhead();
    if (m_probe.active) endProbe();
    if (m_decision.searching && bot->trajectory().searching()) {
        std::vector<TickInput> dropped;
        (void)bot->trajectory().finishSearch(dropped);  // puts the game state back
    }
    if (m_decision.routeLeg) {
        if (auto* traj = bot->trajectory().unsafeInner(); traj && traj->legActive()) (void)traj->finishLeg();
    }
    m_decision = Decision{};
    m_pairSecondPass = false;
    m_probe = Probe{};
    // A jump back still to be made (a probe's way on, a fork or route jump) is
    // dropped, and the forced decision it was going back for with it.
    m_goTo = UINT64_MAX;
    m_forkForceAt = UINT64_MAX;
    m_forceRouteAt = UINT64_MAX;

    m_orbBackup = true;
    const uint64_t now = currentTick();
    m_orbBackupTick = now;
    m_stuckDecisions = m_stats.decisions;
    if (!absense::stuckWork()) m_stuckWallSeconds = 0.0;
    // From here only the best tick moving on starts the count over (a fork
    // jump's new route counted its own furthest too: pf_fork_dual).
    m_forkBest = 0;

    const double scale = std::max(1.0, bot->updater().getTps() / 240.0);
    // In realtime the game can stand a tick or two past where the walk began.
    const uint64_t slack = (uint64_t)std::lround(2.0 * scale);
    std::string where;
    if (m_repair.active && now + slack >= m_repair.from) {
        Trap* trap = trapAt(m_repair.deathTick, (uint64_t)std::lround(32.0 * scale));
        m_repair.probe = trap ? std::min(std::max(0, trap->fails - 1), 7) : 0;  // the first stop, as beginRepair has it
        m_repair.retries = 0;
        m_repair.retryTarget = UINT64_MAX;
        m_repair.routeJumped = true;  // the planned route's jump back has had its look at this dead end
        if (trap) trap->anyway = 0;
        m_plan.clear();
        m_plan2.clear();
        m_planIndex = 0;
        m_phase = Phase::Backtracking;
        where = fmt::format("walking back again from the dead end at tick {}, as far as tick {}", m_repair.deathTick,
                            m_repair.floor);
    } else if (m_phase == Phase::Backtracking && !m_repair.active) {
        where = fmt::format("the dead end at tick {} just found is walked back from with them", m_deadEndAt);
    } else {
        m_plan.clear();
        m_plan2.clear();
        m_planIndex = 0;
        m_planTrace.clear();
        m_planKnownDeath = UINT64_MAX;  // a plan played into a death to see what the game says: not any more
        m_planTail.clear();
        m_planTailTick = UINT64_MAX;
        m_phase = Phase::Deciding;
        where = fmt::format("deciding again from tick {}, {} ticks before the furthest", now,
                            m_stats.bestTick > now ? m_stats.bestTick - now : 0);
    }
    log("stuck: backup plan: the look-ahead now tries clicking orbs it touches; %s (%s)", where.c_str(), why.c_str());
    m_stats.message = "Searching (backup plan: clicking the orbs it touches)";  // a live note; stop() replaces it
}

int AbsensePathfinder::widenLevel(uint64_t at) {
    uint64_t spot = 0;
    if (m_repair.active) {
        spot = m_repair.deathTick;
    } else if (m_lastResume.valid && m_lastResume.deathTick > at) {
        spot = m_lastResume.deathTick;
    }
    if (spot == 0) return 0;
    const double tps = Bot::get()->updater().getTps();
    const Trap* t = trapAt(spot, (uint64_t)std::lround(32.0 * std::max(1.0, tps / 240.0)));
    return t ? t->level : 0;
}

// Every stop down to the floor failed. The search never stops on its own for
// that: the spot's level goes up, and every level widens what is tried at the
// stops already there - the whole search budget at every stop and more of it,
// more of the ideas run over the whole horizon, more random ideas and card
// rounds, the game's word at the floor even
// for a killer the simulation calls static - and the floor goes a second
// further back when anything is kept there (the start too, into the frames
// stored before it), never further from the death than a decision at that
// level still sees. Only the player, closing the level or completing it ends
// the search - and, with pf_start_stop on, a death within a quarter of a
// second of the search's start that has failed at level 8 with no stored
// frame before the start (see kStartStopLevel); the five-minute stuck rule
// in tick() ends it too.
void AbsensePathfinder::escalate(const char* why) {
    auto* bot = Bot::get();
    pauseLive();
    cancelAhead();
    if (m_probe.active) endProbe();
    if (m_decision.searching && bot->trajectory().searching()) {
        std::vector<TickInput> dropped;
        (void)bot->trajectory().finishSearch(dropped);
    }
    if (m_decision.routeLeg) {
        if (auto* traj = bot->trajectory().unsafeInner(); traj && traj->legActive()) (void)traj->finishLeg();
    }
    m_decision = Decision{};
    m_pairSecondPass = false;
    m_plan.clear();
    m_plan2.clear();
    m_planIndex = 0;
    m_goTo = UINT64_MAX;

    const double tps = bot->updater().getTps();
    const double scale = std::max(1.0, tps / 240.0);
    Trap* trap = trapAt(m_repair.deathTick, (uint64_t)std::lround(32.0 * scale));
    if (!trap) {
        m_traps.push_back({m_repair.deathTick, 1, m_deadEndX});
        trap = &m_traps.back();
    }
    trap->level++;
    trap->anyway = 0;  // a new level may give the game its word again (see the verdict)
    const int level = trap->level;
    m_stats.escalations++;

    // GucciBot (2026-11-16, pf3 lane; the test switch pf_fork_dual): a mode
    // portal stacked on a dual portal that the path passed untaken is gone
    // back to the first time a walk back fails, not only at the furthest
    // floor: GRIEF's is 12 s before its dead end, and the walk there took
    // about 3 minutes a level, so the five-minute stuck rule ended both
    // 3-hour runs at level 1.
    if (absense::forkJump() && absense::forkDual() && forkJump(why, m_repair.floor, true)) return;
    const double seconds = std::min(kMaxWidenSeconds, kMaxRepairSeconds + (double)level);
    const uint64_t reach = (uint64_t)std::lround(seconds * tps);
    const uint64_t nearest = m_repair.deathTick > reach ? m_repair.deathTick - reach : 0;
    const uint64_t second = (uint64_t)std::max(1.0, std::round(tps));
    const uint64_t lowest = std::max(nearest, m_stats.startTick);
    const uint64_t stepped = m_repair.floor > second ? m_repair.floor - second : 0;
    const uint64_t want = std::max(stepped, lowest);
    char moved[160];
    if (want < m_repair.floor) {
        std::snprintf(moved, sizeof(moved), "the floor goes from tick %llu to %llu", (unsigned long long)m_repair.floor,
                      (unsigned long long)want);
        m_repair.floor = want;
    } else if (m_repair.floor <= m_stats.startTick + 2 && nearest < m_stats.startTick) {
        log("%s (spot at tick %llu): level %d; the floor is where the search started, so the start goes back a step",
            why, (unsigned long long)m_repair.deathTick, level);
        if (moveStartBack()) return;  // the walk starts over from there, at this level
        // GucciBot (2026-11-15, pf2 lane; the test switch pf_start_stop): no
        // frame before the start to go back to, the death is within a
        // quarter of a second of the start (so the search has only a few
        // ticks of input to change), and the spot has failed this many times
        // over: the run stops and says so instead of walking the same few
        // ticks again until the stuck rule (Society, Desideration, Cortex
        // Break: levels in the thousands, 41,000-129,500 log lines in five
        // minutes, never through). Later walks would still try new random
        // ideas, so this is a judgment that a few ticks are tried out, not a
        // proof. A death further from the start walks on as before. The
        // passing levels meet this branch at most once, at level 1
        // (Bloodbath, Cold Sweat).
        const double tps0 = std::max(1.0, tps);
        const double after =
            (double)(m_repair.deathTick > m_stats.startTick ? m_repair.deathTick - m_stats.startTick : 0) / tps0;
        if (absense::startStop() && level >= kStartStopLevel && after <= kStartStopSeconds) {
            // "dies 0.00 s after where the search started" read oddly for a
            // death on the start's own tick, so a death within a few ticks
            // says "right where the search started".
            const std::string why =
                after < 0.05
                    ? fmt::format("the player dies at tick {}, right where the search started, and nothing tried "
                                  "gets past it",
                                  m_repair.deathTick)
                    : fmt::format("the player dies at tick {}, {:.2f} s after where the search started, and nothing "
                                  "tried gets past it",
                                  m_repair.deathTick, after);
            log("%s (spot at tick %llu): level %d, no stored frame before the start to go back to; stopping", why.c_str(),
                (unsigned long long)m_repair.deathTick, level);
            giveUp(why);
            return;
        }
        std::snprintf(moved, sizeof(moved), "the floor stays at tick %llu (no stored frame before the start)",
                      (unsigned long long)m_repair.floor);
    } else {
        // GucciBot (2026-11-16, pf2 lane; the test switch pf_fork_jump): every
        // stop down to the furthest floor failed, so the way past is further
        // back than a decision there can see it. The newest portal the path
        // passed untaken before the floor is gone back to for real and taken
        // (forkJump); without one, as before.
        if (absense::forkJump() && forkJump(why, m_repair.floor)) return;
        std::snprintf(moved, sizeof(moved), "the floor stays at tick %llu (as far from the spot as this level sees)",
                      (unsigned long long)m_repair.floor);
    }
    m_repair.passes++;
    m_repair.probe = 0;
    m_repair.retries = 0;
    m_repair.retryTarget = UINT64_MAX;
    log("%s (spot at tick %llu): level %d - search budget x%d at every stop, decisions see %.0f s before the spot; %s",
        why, (unsigned long long)m_repair.deathTick, level, 1 + std::min(level, 3), seconds, moved);
    m_phase = Phase::Backtracking;
}

// GucciBot (2026-11-16, pf2 lane; the test switch pf_fork_jump): the portals
// of the level a route could take or pass - mode portals and speed portals -
// read once, and after each committed tick the ones whose x the player just
// crossed without taking what they give (the player's mode or speed after the
// tick is not the portal's) within kForkReachY of its y: a fork the path
// chose. Forest Temple's wave flew over a robot portal and its 1x speed
// portal at x 19315-19317 (y 375 against a portal at about 271), entered the
// ball part at 0.5x, and stalled at 83.99% twelve seconds later, past the
// furthest floor (10 s); taken by hand, that portal leads on to 87.51%.
void AbsensePathfinder::noteForks(uint64_t now) {
    auto* pl = PlayLayer::get();
    if (!pl || !pl->m_player1 || !pl->m_objects || pl->m_isPlatformer) return;
    PlayerObject* p = pl->m_player1;
    const float x = p->m_position.x;
    const float prev = m_forkPrevX;
    m_forkPrevX = x;
    // One player only: in the dual part or a two-player level a portal is
    // anyone's, and the drive is one player's.
    // GucciBot (2026-11-16, pf3 lane; pf_fork_dual): ... except a mode portal
    // stacked on a dual portal (onDual): GRIEF hides a cube portal on the dual
    // portal at x 36090 with a hitbox a few units smaller, the route clipped
    // only the dual portal's corner, and the dual wave pair it led to was
    // crushed at a floor-to-ceiling wall 15 s later; through the cube portal
    // the level goes on to 100%. The fork is player 1's crossing, and the
    // jump lands a second before it, before the dual part begins.
    const bool two = pl->m_gameState.m_isDualMode || separateNow();
    if ((two && !absense::forkDual()) || prev <= -1.0e29f || x <= prev) return;
    if (m_forkGatesFor != pl || m_forkGatesCount != (int)pl->m_objects->count()) {
        m_forkGatesFor = pl;
        m_forkGatesCount = (int)pl->m_objects->count();
        m_forkGates.clear();
        for (unsigned i = 0; i < pl->m_objects->count(); i++) {
            auto* o = static_cast<GameObject*>(pl->m_objects->objectAtIndex(i));
            if (!o) continue;
            ForkGate g;
            switch (o->m_objectType) {
                case GameObjectType::CubePortal: g.mode = Trajectory::kModeCube; g.what = "cube portal"; break;
                case GameObjectType::ShipPortal: g.mode = Trajectory::kModeShip; g.what = "ship portal"; break;
                case GameObjectType::BallPortal: g.mode = Trajectory::kModeBall; g.what = "ball portal"; break;
                case GameObjectType::UfoPortal: g.mode = Trajectory::kModeBird; g.what = "UFO portal"; break;
                case GameObjectType::WavePortal: g.mode = Trajectory::kModeDart; g.what = "wave portal"; break;
                case GameObjectType::RobotPortal: g.mode = Trajectory::kModeRobot; g.what = "robot portal"; break;
                case GameObjectType::SpiderPortal: g.mode = Trajectory::kModeSpider; g.what = "spider portal"; break;
                case GameObjectType::SwingPortal: g.mode = Trajectory::kModeSwing; g.what = "swing portal"; break;
                case GameObjectType::Modifier:
                    switch (o->m_objectID) {
                        case 200: g.speed = 0.7f; g.what = "0.5x speed portal"; break;
                        case 201: g.speed = 0.9f; g.what = "1x speed portal"; break;
                        case 202: g.speed = 1.1f; g.what = "2x speed portal"; break;
                        case 203: g.speed = 1.3f; g.what = "3x speed portal"; break;
                        case 1334: g.speed = 1.6f; g.what = "4x speed portal"; break;
                        default: continue;
                    }
                    break;
                default: continue;
            }
            const cocos2d::CCRect r = o->getObjectRect();
            g.x = r.getMidX();
            g.y = r.getMidY();
            g.lo = r.getMinY() - 15.0f;
            g.hi = r.getMaxY() + 15.0f;
            g.uid = o->m_uniqueID;
            m_forkGates.push_back(g);
        }
        // GucciBot (pf3 lane; pf_fork_dual): the mode portals stacked on a
        // dual portal (id 286): within kForkStackX in x, their bands
        // overlapping by kForkStackMinBand.
        for (unsigned i = 0; i < pl->m_objects->count(); i++) {
            auto* o = static_cast<GameObject*>(pl->m_objects->objectAtIndex(i));
            if (!o || o->m_objectID != 286) continue;
            const cocos2d::CCRect r = o->getObjectRect();
            const float dx = r.getMidX(), dlo = r.getMinY() - 15.0f, dhi = r.getMaxY() + 15.0f;
            for (ForkGate& g : m_forkGates) {
                if (g.mode < 0 || std::abs(g.x - dx) > kForkStackX) continue;
                if (std::min(g.hi, dhi) - std::max(g.lo, dlo) >= kForkStackMinBand) g.onDual = true;
            }
        }
        std::sort(m_forkGates.begin(), m_forkGates.end(), [](const ForkGate& a, const ForkGate& b) { return a.x < b.x; });
    }
    if (m_forkWatchX > -1.0e29f && prev > m_forkWatchX + kForkWatchX) m_forkWatchX = -1.0e30f;  // past it: done
    auto it = std::upper_bound(m_forkGates.begin(), m_forkGates.end(), prev,
                               [](float v, const ForkGate& g) { return v < g.x; });
    const int mode = Trajectory::modeOf(p);
    const float y = p->m_position.y;
    for (; it != m_forkGates.end() && it->x <= x; ++it) {
        const ForkGate& g = *it;
        if (two && !g.onDual) continue;  // in the dual part only a portal stacked on a dual portal (pf_fork_dual)
        const bool untaken = g.mode >= 0 ? mode != g.mode : std::abs(p->m_playerSpeed - g.speed) > 0.01f;
        // GucciBot (pf3 lane; log only): what the real game did at a portal
        // near the fork a jump went back to.
        if (m_forkWatchX > -1.0e29f && std::abs(g.x - m_forkWatchX) <= kForkWatchX) {
            static const char* kModes[] = {"cube", "ship", "ball", "UFO", "wave", "robot", "spider", "swing"};
            log("route fork check: the real player crossed the %s at x %.0f at tick %llu: y %.1f (its band %.0f-%.0f), "
                "%s, speed %.2f after the tick - %s",
                g.what, g.x, (unsigned long long)now, y, g.lo, g.hi, mode >= 0 && mode < 8 ? kModes[mode] : "?",
                p->m_playerSpeed, untaken ? "passed it" : "took it");
        }
        if (!untaken || std::abs(y - g.y) > kForkReachY) continue;
        if (!m_forks.empty() && m_forks.back().gate.uid == g.uid && m_forks.back().tick == now) continue;
        m_forks.push_back(Fork{now, g, y});
        if (m_forks.size() > kMaxForks) m_forks.erase(m_forks.begin());
    }
}

// The newest fork before the floor that this spot has not gone back to yet:
// the game goes back for real to a second before its crossing, and the
// decision there drives into the portal (decide). Bounded per spot and per
// run; each jump starts the stuck count over, or the stuck rule would
// end the run soon after it (Forest Temple's floor stayed at 18:55:17 and
// the rule stopped the run at 18:55:47). False when there is none.
bool AbsensePathfinder::forkJump(const char* why, uint64_t floor, bool dualOnly) {
    if (m_forkJumps >= kForkJumpsPerRun) return false;
    if (dualOnly && m_forkDualJumps >= kForkDualJumpsPerRun) return false;
    const double tps = std::max(1.0, Bot::get()->updater().getTps());
    const uint64_t dualReach = (uint64_t)std::lround(kForkDualReachSeconds * tps);
    Trap* trap = trapAt(m_repair.deathTick, (uint64_t)std::lround(32.0 * std::max(1.0, tps / 240.0)));
    if (!trap || (int)trap->forksTried.size() >= kForkJumpsPerSpot) return false;
    const uint64_t lead = (uint64_t)std::lround(kForkLeadSeconds * tps);
    const uint64_t tick = currentTick();
    for (auto it = m_forks.rbegin(); it != m_forks.rend(); ++it) {
        if (it->tick >= floor) continue;
        if (dualOnly && !it->gate.onDual) continue;
        if (dualOnly && m_repair.deathTick > it->tick + dualReach) continue;  // too far back for the early jump
        if (std::find(trap->forksTried.begin(), trap->forksTried.end(), it->gate.uid) != trap->forksTried.end()) continue;
        const uint64_t target = std::max(it->tick > lead ? it->tick - lead : 0, m_stats.startTick);
        if (target >= tick) continue;
        trap->forksTried.push_back(it->gate.uid);
        m_forkJumps++;
        if (dualOnly) m_forkDualJumps++;
        m_stats.forkJumps++;
        m_forkForced = *it;
        m_forkForceAt = target;
        m_forkWatchX = it->gate.x;
        m_goTo = target;
        // The floor is the fork's tick now: a stop after it that fails walks
        // back to it, not past it into ticks the walk has already ruled out.
        m_repair.floor = std::min(m_repair.floor, target);
        restartStuckCount();
        if (absense::forkDual()) m_forkBest = target;  // the new route's furthest, for the stuck rule (pf_fork_dual)
        m_repair.passes++;
        m_repair.probe = 0;
        m_repair.retries = 0;
        m_repair.retryTarget = UINT64_MAX;
        log("%s (spot at tick %llu): level %d; the floor %s at tick %llu, so back to the route fork at x %.0f: the %s%s "
            "passed at y %.0f (its y %.0f) at tick %llu - going back for real to tick %llu to take it (jump %d of %d "
            "for this spot)",
            why, (unsigned long long)m_repair.deathTick, trap->level, dualOnly ? "is" : "stays", (unsigned long long)floor,
            it->gate.x, it->gate.what, it->gate.onDual ? " stacked on a dual portal" : "", it->playerY, it->gate.y,
            (unsigned long long)it->tick, (unsigned long long)target, (int)trap->forksTried.size(), kForkJumpsPerSpot);
        m_phase = Phase::Backtracking;
        return true;
    }
    return false;
}

// The way past is before the tick the search was started at. Rather than
// give up there, the start itself moves back into the frames stored before
// it (backwards stepping keeps one per tick while the player plays), and
// the search starts over from the earliest one within the limit, as if it
// had been started there. Never further from the spot than a decision can
// still see it, or a hopeless spot would walk it all the way back to the
// beginning of the level.
bool AbsensePathfinder::moveStartBack() {
    auto* bot = Bot::get();
    auto& updater = bot->updater();
    auto& pf = bot->practiceFix();
    const double tps = updater.getTps();
    const uint64_t limit = (uint64_t)std::max(1.0, kBackSeconds * tps);
    // A third of the limit (a second) at a time: far enough to matter, not
    // so far it looks like the level restarting.
    const uint64_t step = std::max<uint64_t>(1, limit / 3);
    uint64_t earliest = m_stats.startTick > step ? m_stats.startTick - step : 0;
    // Bounded by the spot, not by a count of moves (four, then "AbsensePathfinder
    // stopped"): the start never goes further from the death being repaired
    // than a decision at the spot's level can still see (see escalate), so a
    // hopeless spot cannot walk it back to the beginning of the level, and a
    // spot the start is close to can always take the next step.
    if (m_repair.active) {
        const uint64_t reach =
            (uint64_t)std::lround(std::min(kMaxWidenSeconds, kMaxRepairSeconds + (double)widenLevel()) * tps);
        if (m_repair.deathTick > reach) earliest = std::max(earliest, m_repair.deathTick - reach);
    }
    if (earliest + 1 >= m_stats.startTick) return false;
    pauseLive();
    cancelAhead();
    int stored = -1;
    for (int i = 0; i < (int)pf.m_storedFrames.size(); i++) {
        const uint64_t f = pf.m_storedFrames[(size_t)i].frame;
        if (f >= earliest && f + 1 < m_stats.startTick) {  // the earliest within the limit
            stored = i;
            break;
        }
    }
    if (stored < 0) return false;
    const uint64_t landing = pf.m_storedFrames[(size_t)stored].frame;
    const uint64_t was = m_stats.startTick;
    m_startMoves++;
    log("the way past is before tick %llu where it was started; moving the start back to tick %llu (move %d, level %d)",
        (unsigned long long)was, (unsigned long long)landing, m_startMoves, widenLevel());

    // The search starts over from there.
    if (m_probe.active) endProbe();
    if (m_decision.searching && bot->trajectory().searching()) {
        std::vector<TickInput> dropped;
        (void)bot->trajectory().finishSearch(dropped);
    }
    if (m_decision.routeLeg) {
        if (auto* traj = bot->trajectory().unsafeInner(); traj && traj->legActive()) (void)traj->finishLeg();
    }
    m_decision = Decision{};
    m_pairSecondPass = false;
    m_probe = Probe{};
    m_goTo = UINT64_MAX;
    m_plan.clear();
    m_plan2.clear();
    m_planIndex = 0;
    m_planTrace.clear();
    m_history.clear();
    m_history2.clear();
    m_historyPair.clear();
    m_repair = Repair{};
    m_lastResume = LastResume{};
    m_routeChoices.clear();
    m_forceRouteAt = UINT64_MAX;
    m_forks.clear();
    m_forkPrevX = -1.0e30f;
    m_forkForceAt = UINT64_MAX;
    m_deadEndAt = 0;
    m_deadEndReal = false;
    m_deadEndUnseen = false;
    m_deadEndX = 0.0f;
    m_stats.startTick = landing;
    // The old start's kept state is past the new one and nothing points at it
    // any more: it is let go of here, or its whole checkpoint leaks per move.
    if (m_hasStartAnchor && m_startAnchor.state.m_checkpoint) m_startAnchor.state.m_checkpoint->release();
    m_startAnchor = Anchor();
    m_hasStartAnchor = false;  // the kept state of the old start is past the new one; a new one is kept on landing
    // The furthest path first: kept after the clip it was the replay cut back
    // to the new start, and the "-furthest" file lost everything past it.
    if (currentTick() >= m_stats.bestTick) rememberBest();
    // The replay's actions between there and the old start were the
    // player's: they go, exactly as at a start.
    auto& rs = bot->replaySystem();
    rs.m_actionAtom.clipFrom((uint32_t)landing + 1);  // GucciBot's labels: see start()
    rs.m_inputIndex = rs.m_actionAtom.length();

    m_backtrackTarget = landing;
    m_restepTo = landing;
    m_expectReset = true;
    m_restorePending = true;
    m_restepping = false;
    m_wouldDie = false;
    updater.backwardsStep((int)(pf.m_storedFrames.size() - (size_t)stored));
    m_phase = Phase::Restoring;
    return true;
}

// The real game got as far as these ideas were judged to last: now they
// are learned (the way past, the idea that worked again, the kind that won).
void AbsensePathfinder::confirmLessons(uint64_t now) {
    if (m_lessons.empty()) return;
    auto& mem = absense::memory::Store::get();
    const bool learning = SLSettings::get()->pathfinder.learn && mem.isOpen();
    for (auto it = m_lessons.begin(); it != m_lessons.end();) {
        if (it->confirmAt > now) {
            ++it;
            continue;
        }
        if (learning) {
            mem.win(it->situation, it->name);
            if (it->memoryIndex >= 0) {
                mem.won((size_t)it->memoryIndex);
                m_stats.rememberedWins++;
            } else if (!it->inputs.empty()) {
                mem.remember(it->state, it->inputs, it->lasted, true);
            }
        }
        it = m_lessons.erase(it);
    }
}

void AbsensePathfinder::dropLessonsAfter(uint64_t tick) {
    std::erase_if(m_lessons, [tick](const Lesson& l) { return l.confirmAt > tick; });
}

void AbsensePathfinder::noteRouteChoice(const RouteChoice& choice) {
    // A decision made again at a tick (a probe's, one after going back)
    // replaces what was noted there and everything after it.
    std::erase_if(m_routeChoices, [&](const RouteChoice& r) { return r.tick >= choice.tick; });
    m_routeChoices.push_back(choice);
    // A long level makes thousands of them: the oldest go first.
    if (m_routeChoices.size() > 4096) m_routeChoices.erase(m_routeChoices.begin(), m_routeChoices.begin() + 1024);
}

void AbsensePathfinder::resumeFrom(uint64_t tick) {
    log("resuming at tick %llu, %llu ticks before the dead end at %llu (%d stops tried)", (unsigned long long)tick,
        (unsigned long long)(m_repair.deathTick - tick), (unsigned long long)m_repair.deathTick, m_repair.probe);
    m_lastResume.valid = true;
    m_lastResume.tick = tick;
    m_lastResume.deathTick = m_repair.deathTick;
    m_lastResume.probe = m_repair.probe;
    m_lastResume.retries = m_repair.retries;
    m_lastResume.counted = false;
    m_repair.active = false;
    m_repair.failed.clear();
    m_repair.failed2.clear();
    m_repair.failedPair.clear();
}

void AbsensePathfinder::probe() {
    if (!m_probe.active) {
        m_phase = Phase::Deciding;
        return;
    }
    decide();
}

void AbsensePathfinder::endProbe() {
    m_probe.active = false;
    Bot::get()->trajectory().useStart(nullptr);
}

bool AbsensePathfinder::applyInput(const TickInput& in, bool player2) {
    auto* pl = PlayLayer::get();
    if (!pl) return false;
    // Whatever the player pressed meanwhile is not part of the search
    // (player 1's inputs are queued first; player 2's are added to them).
    if (!player2) pl->m_queuedButtons.clear();
    bool down = playerHeld(player2);
    // GucciBot (2026-10-23): player2 is the player (playerHeld reads it), and
    // GD is given the side that moves it (see sideFor): the raw flag drove the
    // other player under Flip 2-Player Controls outside platformer.
    const bool side = Bot::get()->replaySystem().sideFor(pl, player2);
    for (uint8_t k = 0; k < in.presses; k++) {
        if (down) pl->queueButton(1, false, side, 0.0);
        pl->queueButton(1, true, side, 0.0);
        down = true;
    }
    if (down != in.held) {
        pl->queueButton(1, in.held, side, 0.0);
    }
    return true;
}

void AbsensePathfinder::stepGame() {
    const auto t0 = std::chrono::steady_clock::now();
    auto& updater = Bot::get()->updater();
    updater.setPaused(true);
    updater.stepOnce();
    CCScheduler::get()->update(static_cast<float>(updater.getPhysicsDt()));
    Bot::get()->trajectory().realStateChanged();  // the player has moved: the copies come from it again
    m_stats.secondsReal += secondsSince(t0);
}

bool AbsensePathfinder::commitTick() {
    if (m_planIndex >= m_plan.size()) {
        m_phase = Phase::Deciding;
        return true;
    }
    auto* pl = PlayLayer::get();
    if (!pl) return false;
    const uint64_t tick = currentTick();
    const TickInput in = m_plan[m_planIndex];
    const bool twoPlayer = m_planIndex < m_plan2.size() && separateNow();
    const TickInput in2 = twoPlayer ? m_plan2[m_planIndex] : TickInput{0, playerHeld(true)};
    m_planIndex++;

    applyInput(in);
    if (twoPlayer) applyInput(in2, true);
    m_wouldDie = false;
    stepGame();
    return afterTick(tick, in, in2);
}

// After a tick of the plan has run (stepped here, or by the game itself in
// realtime): the history, the kept start, and whether the game agreed.
bool AbsensePathfinder::afterTick(uint64_t tick, const TickInput& in, const TickInput& in2) {
    auto* pl = PlayLayer::get();
    if (!pl) return false;
    Bot::get()->trajectory().realStateChanged();  // a tick has run: the player is somewhere else
    // The tick after this one: what the frame counter reads once the tick
    // has run (in realtime it may or may not have advanced yet).
    const uint64_t now = tick + 1;
    const size_t idx = (size_t)(tick - m_stats.startTick);
    if (m_history.size() <= idx) m_history.resize(idx + 1);
    m_history[idx] = in;
    if (m_history2.size() <= idx) m_history2.resize(idx + 1);
    m_history2[idx] = in2;
    if (m_historyPair.size() <= idx) m_historyPair.resize(idx + 1, 0);
    m_historyPair[idx] = separateNow() ? 1 : 0;
    m_stats.committedTicks++;
    const bool died = m_wouldDie || pl->m_player1->m_isDead || pl->m_playerDied;
    // A tick that killed the player confirms nothing: a lesson due exactly now
    // promised this very tick alive (its plan lasted `survived` whole ticks).
    if (!died) confirmLessons(now);
    keepStart(now);
    // GucciBot (2026-11-16, pf2 lane; pf_fork_jump): a portal passed untaken.
    if (absense::forkJump()) {
        if (!died) noteForks(now);
        else m_forkPrevX = -1.0e30f;
    }

    // GucciBot (2026-11-18, pfharden lane): once a run, where GD's end
    // animation began and whether player 1 was locked for it (what the hit
    // check in onWouldDie relies on).
    if (!m_endSeen && pl->m_levelEndAnimationStarted) {
        m_endSeen = true;
        log("tick %llu: GD's end animation has started (player 1 %s)", (unsigned long long)now,
            pl->m_player1->m_isLocked ? "locked" : "NOT locked");
    }
    if (m_completed) return false;  // handled by tick()

    if (died) {
        // GucciBot (2026-11-12): where the simulation had the player on this
        // tick, read before the plan is dropped below (the miss line).
        const size_t missIndex = m_planIndex;
        TraceSample missExpected;
        const bool missHasSample = m_planIndex >= 1 && m_planIndex <= m_planTrace.size() &&
                                   m_planTrace[m_planIndex - 1].tick > 0;
        if (missHasSample) missExpected = m_planTrace[m_planIndex - 1];
        const size_t missTraceSize = m_planTrace.size();
        m_stats.deadEnds++;
        m_deathKept = std::min(m_deathKept, now);  // until a restore lands before it
        pauseLive();
        cancelAhead();
        log("died at tick %llu while committing (%s)", (unsigned long long)now, m_stats.lastDecision.c_str());
        m_plan.clear();
        m_plan2.clear();
        m_planIndex = 0;
        m_deadEndAt = now;
        m_deadEndReal = true;
        m_deadEndX = pl->m_player1->m_position.x;
        // The simulation approved this plan and the game killed it: something
        // it does not model is here (a block that moves, a trigger). The spot
        // is kept as deadly for the simulation from now on, so it looks for a
        // way around it instead of approving the same path again. (A death
        // the simulation did see coming - the idea was played to find out -
        // teaches it nothing.)
        const bool expected = m_planKnownDeath != UINT64_MAX && now + 2 >= m_planKnownDeath;
        m_deadEndUnseen = !expected;
        if (expected && m_planKiller != 0 && m_confirmedKillers.insert(m_planKiller).second) {
            log("the game agreed: the object the plan died at (unique id %d) is deadly; the search will not play into it again",
                m_planKiller);
        }
        // A death the pathfinder did not intercept itself (the game killed
        // the player outright) names no object: it is uncertain, as every
        // death was before any of this.
        const world::Certainty killedBy = m_wouldDie ? m_wouldDieCertainty : world::Certainty::Uncertain;
        // A spot is only worth keeping where the World cannot follow what
        // killed the player. At an object it does follow - one nothing in the
        // level can move, or one every trigger that reaches it is a kind the
        // World runs - the simulation and the game already agree about where
        // it is, and a rect that kills every run through that corridor for the
        // rest of the attempt buys nothing; the search learns from those
        // deaths as confirmed killers instead.
        // GucciBot (2026-11-12): what killed it and where the simulation had
        // the player on that tick, so a miss names its cause in the log: the
        // same place means the copy has the object wrong, another place the
        // player's physics.
        if (!expected) {
            const TraceSample* ex = missHasSample ? &missExpected : nullptr;
            PlayerObject* p = m_wouldDieP2 && pl->m_player2 ? pl->m_player2 : pl->m_player1;
            log("  missed death: %s; killed by %s; real player%s (%.2f, %.2f) vy %.3f rot %.1f%s%s, simulated (%s) on "
                "plan tick %zu of %zu",
                m_wouldDie ? "caught" : "not caught", m_wouldDie ? m_wouldDieWhat.c_str() : "?",
                m_wouldDieP2 ? " 2" : "", p->m_position.x, p->m_position.y, (double)p->m_yVelocity, p->getRotation(),
                p->m_isUpsideDown ? " upside-down" : "", p->m_vehicleSize < 1.0f ? " mini" : "",
                ex ? fmt::format("{:.2f}, {:.2f} vy {:.3f} rot {:.1f} mode {}{}", ex->x, ex->y, ex->yVel, ex->rotation,
                                 (int)ex->mode, ex->dead ? " dead" : "")
                         .c_str()
                   : "no sample",
                missIndex, missTraceSize);
        }
        if (!expected && killedBy != world::Certainty::Uncertain) {
            log("the simulation did not see that death, but what it happened at is %s: no spot kept",
                world::certaintyName(killedBy));
        }
        if (!expected && killedBy == world::Certainty::Uncertain) {
            cocos2d::CCRect spot = m_wouldDie ? m_wouldDieRect : pl->m_player1->getObjectRect(0.3f, 0.3f);
            // The spot covers the way in, not just the point of impact: the
            // simulation is often a tick or two late here, so the next try
            // slips past a rect around the death alone and dies just after it
            // (two deaths 5 units apart, then a third...). The last few ticks
            // of the path that led in are poisoned with it.
            {
                const size_t at = m_planIndex >= 1 ? m_planIndex - 1 : 0;
                // The last few ticks of the way in: a fixed four is 17 ms at
                // 240 TPS and 4 ms at 1000, where the spot hardly stretches at
                // all and the next try dies just past it again.
                const size_t span = (size_t)std::max<long>(1, std::lround(4.0 * std::max(1.0, Bot::get()->updater().getTps() / 240.0)));
                const size_t back = at >= span ? at - span : 0;
                if (back < m_planTrace.size() && at < m_planTrace.size() && m_planTrace[back].tick > 0 &&
                    m_planTrace[at].tick > 0) {
                    // The way in is the dead player's own path: player 2's from
                    // the trace when it was the one the game killed.
                    const bool p2 = m_wouldDie && m_wouldDieP2 && m_planTrace[at].dual;
                    const TraceSample& b = m_planTrace[back];
                    const TraceSample& a = m_planTrace[at];
                    const float dx = std::clamp((p2 ? b.x2 : b.x) - (p2 ? a.x2 : a.x), -45.0f, 45.0f);
                    const float dy = std::clamp((p2 ? b.y2 : b.y) - (p2 ? a.y2 : a.y), -45.0f, 45.0f);
                    const float minX = std::min(spot.getMinX(), spot.getMinX() + dx);
                    const float minY = std::min(spot.getMinY(), spot.getMinY() + dy);
                    const float maxX = std::max(spot.getMaxX(), spot.getMaxX() + dx);
                    const float maxY = std::max(spot.getMaxY(), spot.getMaxY() + dy);
                    spot = cocos2d::CCRect(minX, minY, maxX - minX, maxY - minY);
                }
            }
            spot.origin.x -= 3.0f;
            spot.origin.y -= 3.0f;
            spot.size.width += 6.0f;
            spot.size.height += 6.0f;
            // The spot belongs to this real tick: a run only dies in it while
            // it is passing through that moment (Trajectory::hitsPhantom).
            Bot::get()->trajectory().addPhantom(spot, (int)now);
            m_stats.phantoms++;
            log("the simulation did not see that death: (%.1f, %.1f) %.0fx%.0f is a spot to avoid around tick %llu (%zu kept)",
                spot.getMidX(), spot.getMidY(), spot.size.width, spot.size.height, (unsigned long long)now,
                Bot::get()->trajectory().phantomCount());
        }
        m_phase = Phase::Backtracking;
        return false;
    }

    const double anchorScale = std::max(1.0, Bot::get()->updater().getTps() / 240.0);
    const uint32_t every = std::max<uint32_t>(SLSettings::get()->pathfinder.anchorEvery,
                                              (uint32_t)std::lround(kAnchorEveryMin * anchorScale));
    if ((now - m_stats.startTick) % every == 0) keepAnchor(now);
    if ((now - m_stats.startTick) % 64 == 0) Bot::get()->trajectory().dropPhantomsBefore(playerX() - 1500.0f);
    noteProgress();

    // The plan was chosen on the simulation's word; when the real game has
    // gone somewhere else, the rest of the plan is built on sand - think
    // again from where the player really is (a few ticks between rethinks,
    // or a simulation that is always a little off would never get anywhere).
    // GucciBot (2026-10-24): every tick of the plan, the ticks of a plan
    // decided ahead and appended included (see m_lastReplanTick); a sample of
    // tick 0 only fills out a trace that ended early (see the commit).
    if (m_planIndex >= 1 && m_planIndex <= m_planTrace.size() && pl->m_player1 &&
        m_planTrace[m_planIndex - 1].tick > 0) {
        const TraceSample& expected = m_planTrace[m_planIndex - 1];
        // A run switches on a dual or solo portal now (Sim::enterDual), so a
        // plan can be judged across one. This stays until the two can be held
        // against each other with the game running: if the real game ends up
        // with a different number of players than the plan was judged with,
        // the rest of the plan was judged for the wrong players, and thinking
        // again from here costs a decision rather than an attempt.
        const bool dualNow = pl->m_player2 && pl->m_gameState.m_isDualMode;
        if (expected.dual != dualNow && m_planIndex < m_plan.size()) {
            log("the game %s dual mode at tick %llu but the plan was judged %s it: thinking again from here",
                dualNow ? "entered" : "left", (unsigned long long)now, dualNow ? "without" : "with");
            if (m_live) m_pauseAt = now;
            pauseLive();
            cancelAhead();
            m_planTrace.clear();
            m_phase = Phase::Deciding;  // the rest of the plan stays one of the ideas, judged with the right copies now
            return true;
        }
        float dx = std::abs(pl->m_player1->m_position.x - expected.x);
        float dy = std::abs(pl->m_player1->m_position.y - expected.y);
        if (expected.dual && pl->m_player2 && pl->m_gameState.m_isDualMode) {
            dx = std::max(dx, std::abs(pl->m_player2->m_position.x - expected.x2));
            dy = std::max(dy, std::abs(pl->m_player2->m_position.y - expected.y2));
        }
        // The gap between rethinks is a time, not a tick count: 33 ms at 240
        // TPS and 8 ms at 1000, where a decision costs seconds.
        const uint64_t replanGap = (uint64_t)std::max<long>(1, std::lround((double)kMinTicksBetweenReplans * anchorScale));
        if ((dx > kDivergence || dy > kDivergence) && now >= m_lastReplanTick + replanGap) {
            m_stats.divergences++;
            log("real path left the simulated one at tick %llu (off by %.2f, %.2f): thinking again from here",
                (unsigned long long)now, dx, dy);
            // GucciBot (2026-10-23): what differs, for the cause - The
            // Nightmare's 75% wall is a 1.74-unit part at tick 16371 that a
            // plain run from the same tick never shows.
            {
                PlayerObject* p = pl->m_player1;
                const TraceSample* prev = m_planIndex >= 2 ? &m_planTrace[m_planIndex - 2] : nullptr;
                log("  real: y %.3f vy %.3f%s%s%s; simulated: y %.3f vy %.3f%s%s%s; the tick before, simulated y %.3f vy "
                    "%.3f; plan tick %zu of %zu",
                    p->m_position.y, (double)p->m_yVelocity, p->m_isOnGround ? " ground" : "",
                    p->m_isUpsideDown ? " upside-down" : "", p->m_isBall ? " ball" : "", expected.y,
                    (double)expected.yVel, expected.onGround ? " ground" : "", expected.upsideDown ? " upside-down" : "",
                    expected.held ? " held" : "", prev ? prev->y : 0.0f, prev ? (double)prev->yVel : 0.0, m_planIndex,
                    m_planTrace.size());
            }
            if (m_live) m_pauseAt = now;  // the frame's remaining ticks still run: back to here first
            pauseLive();
            cancelAhead();
            m_planTrace.clear();
            m_phase = Phase::Deciding;  // the rest of the plan stays one of the ideas
        }
    }
    return true;
}

// Distance of the n-th stop back from the dead end: one tick at a time for
// the first few, then growing steps (4, 6, 8, 12, 16, 24, 32 ...), scaled
// with the tick rate so it means the same amount of time at any TPS.
uint64_t AbsensePathfinder::backDistance(int probe) const {
    const double tps = Bot::get()->updater().getTps();
    const double scale = std::max(1.0, tps / 240.0);
    if (probe <= 0) return 0;
    double d;
    if (probe <= 4) {
        d = probe;
    } else {
        // 4 * (1.5, 2, 3, 4, 6, 8 ...): alternating x1.5 and x1.333
        d = 4.0;
        for (int i = 4; i < probe; i++) d *= (i % 2 == 0) ? 1.5 : (4.0 / 3.0);
    }
    return (uint64_t)std::max(1.0, std::round(d * scale));
}

void AbsensePathfinder::beginRepair() {
    // In realtime the rest of the frame's ticks run on past the death (the
    // pause takes effect at the next frame): the dead end is where afterTick
    // said, not where the counter reads now.
    const uint64_t tick = m_deadEndReal ? std::min(currentTick(), m_deadEndAt) : currentTick();
    // Where the obstacle is: the real death, or the death the simulation
    // sees ahead when the dead end was its verdict.
    const uint64_t obstacle = std::max(m_deadEndAt, tick);
    const auto& cfg = SLSettings::get()->pathfinder;
    const double tps = Bot::get()->updater().getTps();
    const double scale = std::max(1.0, tps / 240.0);
    const uint64_t limit = (uint64_t)std::max(1.0, kBackSeconds * tps);

    // Dying again around the same spot (a few ticks either way count as the
    // same spot, so gaining a tick or two does not reset it): this repair
    // starts one stop further back than the last one did, so every failure
    // moves the retry a little earlier instead of hammering the same tick.
    const uint64_t slack = (uint64_t)std::lround(32.0 * scale);
    // The obstacle's x, not the player's: a dead end the simulation
    // declares from far before the spot must be filed under the same spot
    // as a real death at it (the memory matches spots within 100 units).
    // (GucciBot: the repair keeps it too - a rescue leg aims past it.)
    auto* layer = PlayLayer::get();
    const float atX = m_deadEndAt != 0 ? m_deadEndX
                                       : (layer && layer->m_player1 ? layer->m_player1->m_position.x : 0.0f);
    Trap* trap = trapAt(obstacle, slack);
    if (trap) {
        // Only a real death counts: the simulation declaring the same dead end
        // again is the search still looking, not the spot biting again, and
        // counting those sent every repair hundreds of ticks back.
        if (m_deadEndReal) {
            trap->fails++;
        } else if (m_lastResume.valid && !m_lastResume.counted && tick > m_lastResume.tick &&
                   trapAt(m_lastResume.deathTick, slack) == trap) {
            // GucciBot (2026-09-30): ... except the one that closes a loop. The
            // repair went back, played the way it found, and came back to the
            // same spot with no way past it: that way failed as surely as a
            // death, once per resume. Uncounted, a loop the simulation closes
            // every time (the dead end declared a few ticks short of the spot)
            // never added to the spot and never widened it (Bloodbath's UFO:
            // "1 here so far" on every pass).
            trap->fails++;
            m_lastResume.counted = true;
            log("the way found from tick %llu did not get past the spot at %llu (%d here so far)",
                (unsigned long long)m_lastResume.tick, (unsigned long long)obstacle, trap->fails);
        }
    } else {
        const bool learning = SLSettings::get()->pathfinder.learn && absense::memory::Store::get().isOpen();
        const int known = learning ? absense::memory::Store::get().spotFails(atX) : 0;
        m_traps.push_back({obstacle, std::max(1, known), atX});
        trap = &m_traps.back();
        if (known > 0) log("this spot bit %d times in earlier runs: the repair starts further back at once", known);
    }
    if (SLSettings::get()->pathfinder.learn) absense::memory::Store::get().spotFailed(trap->x, trap->fails);

    // Dying here again and again means the game keeps dying where the
    // simulation sees a way. That stopped the search; now every so many real
    // deaths the spot widens (see escalate) and the count starts again, as far
    // back as a repair here begins anyway.
    if (trap->fails > kMaxFailsPerSpot) {
        trap->fails = 8;
        trap->level++;
        trap->anyway = 0;
        m_stats.escalations++;
        log("dead end at tick %llu: %d real deaths around here; the spot widens to level %d", (unsigned long long)tick,
            kMaxFailsPerSpot, trap->level);
    }

    m_repair.active = true;
    m_repair.deathTick = obstacle;
    m_repair.deathX = atX;
    m_repair.from = tick;
    // A widened spot begins its walk a second further back a level, up to three.
    const uint64_t back = limit + (uint64_t)std::lround((double)std::min(trap->level, 3) * tps);
    m_repair.floor = tick > m_stats.startTick + back ? tick - back : m_stats.startTick;
    // Never past the point where an idea can still be run as far as the spot:
    // from further back every idea is approved on "survives the horizon" and
    // replays into the same death (6.4 s of replay per try on Slaughterhouse).
    // A widened spot's decisions see further (see decide), so its floor may too.
    {
        const uint64_t reach =
            (uint64_t)std::lround(std::min(kMaxWidenSeconds, kMaxRepairSeconds + (double)trap->level) * tps);
        const uint64_t earliest = obstacle > reach ? obstacle - reach : m_stats.startTick;
        if (m_repair.floor < earliest) m_repair.floor = std::max(earliest, m_stats.startTick);
    }
    m_repair.failed = m_history;
    m_repair.failed2 = m_history2;
    m_repair.failedPair = m_historyPair;
    m_repair.retryTarget = UINT64_MAX;
    m_repair.passes = 0;  // a retry is a new repair: the passes of the one that resumed are not its own
    m_repair.routeJumped = false;

    // Died at the same spot again after resuming from a stop with an idea
    // the simulation approved of: the game disagrees with the simulation
    // here, so another idea from that same stop is worth more than a stop
    // further back (the failed one is remembered there and skipped).
    if (m_lastResume.valid && m_lastResume.tick + (uint64_t)std::lround(kMinRetryDistance * scale) <= tick &&
        tick <= m_lastResume.tick + (uint64_t)std::lround(240.0 * scale) &&  // a resume a second or more back is not "the same stop" any more
        trapAt(m_lastResume.deathTick, slack) == trap && m_lastResume.retries < kRetriesPerStop) {
        m_repair.retries = m_lastResume.retries + 1;
        m_repair.probe = m_lastResume.probe;
        m_repair.retryTarget = m_lastResume.tick;
        log("dead end at tick %llu again (%d here so far); trying something else from tick %llu (retry %d of %d)",
            (unsigned long long)tick, trap->fails, (unsigned long long)m_lastResume.tick, m_repair.retries, kRetriesPerStop);
        return;
    }
    m_repair.retries = 0;
    m_repair.passes = 0;
    m_repair.probe = std::min(trap->fails - 1, 7);  // the next stop is probe + 1: backDistance(8) = 16 ticks at 240 TPS
    // The game killed the player where the simulation saw nothing: the stops
    // one and two ticks back cannot change anything (the player is already
    // committed, and the simulation approves the same idea again), so the
    // first stop is about a tenth of a second back. Only for a death the game
    // really dealt: the flag belongs to that dead end, and a dead end the
    // simulation declared used to inherit it from the last real one.
    if (m_deadEndReal && m_deadEndUnseen) m_repair.probe = std::max(m_repair.probe, 6);
    if (obstacle > tick) {
        log("dead end at tick %llu: the simulation sees the death at %llu (%d here so far); looking back one stop at a time, "
            "no further than tick %llu",
            (unsigned long long)tick, (unsigned long long)obstacle, trap->fails, (unsigned long long)m_repair.floor);
    } else {
        log("dead end at tick %llu (%d here so far); looking back one stop at a time, no further than tick %llu",
            (unsigned long long)tick, trap->fails, (unsigned long long)m_repair.floor);
    }
}

AbsensePathfinder::Trap* AbsensePathfinder::trapAt(uint64_t tick, uint64_t slack) {
    for (Trap& t : m_traps) {
        if (tick + slack >= t.tick && tick <= t.tick + slack) return &t;
    }
    return nullptr;
}

void AbsensePathfinder::beginBacktrack() {
    auto* bot = Bot::get();
    auto& updater = bot->updater();
    auto& pf = bot->practiceFix();
    pauseLive();
    cancelAhead();
    // A realtime death is noticed a tick or two late: the stops count back
    // from where the game died, not from where the counter came to rest.
    const uint64_t tick = m_deadEndReal ? std::min(currentTick(), m_deadEndAt) : currentTick();
    const auto& cfg = SLSettings::get()->pathfinder;
    const double tps = updater.getTps();
    const uint64_t limit = (uint64_t)std::max(1.0, kBackSeconds * tps);

    if (!m_repair.active) beginRepair();
    if (!isRunning()) return;

    // Step R5 of AI_PATHFINDER_PLAN.md: with the planned route followed, a dead
    // end goes straight back to the last decision that left the route while
    // its way to the gate was there - however far back that is - and takes the
    // route there. The walk below asks one idea at each stop to get past the
    // dead end on its own, and past a choice that left the route none can:
    // LIMBO took an orb off the route at 1.5%, died at 2%, and walked back stop
    // by stop to the start of the level. Once per repair, and once per spot for
    // each decision gone back to (Trap::routeForced); then the walk as before.
    // Not with Route drives (docs/ROUTE_ENGINE_PLAN.md step 5): its decisions
    // never leave the route that way, and the jump back to the gate that
    // caused a dead end is step 6's, with a ledger behind it.
    if (absense::route::guidanceEnabled() && !absense::route::drivesEnabled() && !m_repair.routeJumped &&
        m_goTo == UINT64_MAX && m_repair.retryTarget == UINT64_MAX) {
        m_repair.routeJumped = true;
        Trap* trap = trapAt(m_repair.deathTick, (uint64_t)std::lround(32.0 * std::max(1.0, tps / 240.0)));
        for (auto it = m_routeChoices.rbegin(); it != m_routeChoices.rend(); ++it) {
            if (it->tick >= tick || it->tick < m_stats.startTick || it->taken || !it->reached) continue;
            // GucciBot (docs/ROUTE_ENGINE_PLAN.md step 1b): no further back
            // than the repair's own floor. Unbounded, a dead end went 3137
            // ticks back on Deadlocked and 3753 on ToE2 to retake a route idea
            // that had nothing to do with it, and came straight back to die in
            // the same place. Jumping back to the decision that caused a dead
            // end is the route engine's job (step 6), with a ledger behind it.
            if (it->tick < m_repair.floor) break;
            // ... and only one whose route idea lasted to the dead end there:
            // the forced verdict asks that of it, and the ideas repeat now, so
            // a jump to one that did not is a real rewind for nothing.
            if (it->routeSurvived >= 0 && it->horizon > 0) {
                const uint64_t want =
                    std::min<uint64_t>(m_repair.deathTick > it->tick ? m_repair.deathTick - it->tick + 8 : 8,
                                       (uint64_t)it->horizon);
                if ((uint64_t)it->routeSurvived < want) continue;
            }
            if (trap && std::find(trap->routeForced.begin(), trap->routeForced.end(), it->tick) != trap->routeForced.end())
                continue;
            if (trap) trap->routeForced.push_back(it->tick);
            m_forceRouteAt = it->tick;
            m_goTo = it->tick;
            m_stats.routeJumps++;
            log("route: back to tick %llu (x %.0f), the last decision that left the planned route before the dead end at "
                "%llu; the route's way to x %.0f is taken there",
                (unsigned long long)it->tick, it->x, (unsigned long long)m_repair.deathTick, it->gateX);
            break;
        }
    }
    // At the start there is nothing behind the game: the stop below is then
    // the tick it is at, decided in place, and a floor that fails widens the
    // spot (see escalate) - it never ends the search.

    // The next stop back (or the same one again, for another idea), or the
    // stop a probe found a way on from.
    uint64_t target;
    const bool probed = m_goTo != UINT64_MAX && m_goTo < tick;
    const bool retry = !probed && m_repair.retryTarget != UINT64_MAX && m_repair.retryTarget < tick;
    if (probed) {
        target = m_goTo;
        m_goTo = UINT64_MAX;
    } else if (retry) {
        target = m_repair.retryTarget;
        m_repair.retryTarget = UINT64_MAX;
    } else {
        // The next stop that is actually before where the game is now. After
        // a real step back, the stops counted from the dead end all landed on
        // the same tick until the distance caught up (14 looks at one tick).
        m_repair.probe++;
        // Every walk after the first stops a third, then two thirds, of the way
        // along each gap to the next stop: walked again on the same ticks a walk
        // started every idea from the same states (four passes printed the same
        // best idea at all nineteen stops on UNKNOWN).
        const auto stopBack = [this](int p) {
            const uint64_t at = backDistance(p);
            const int phase = m_repair.passes % 3;
            return phase == 0 ? at : at + (backDistance(p + 1) - at) * (uint64_t)phase / 3;
        };
        uint64_t back = stopBack(m_repair.probe);
        target = m_repair.from > m_stats.startTick + back ? m_repair.from - back : m_stats.startTick;
        while (target >= tick && target > m_stats.startTick && m_repair.probe < 64) {
            m_repair.probe++;
            back = stopBack(m_repair.probe);
            target = m_repair.from > m_stats.startTick + back ? m_repair.from - back : m_stats.startTick;
        }
    }
    if (target >= tick) target = tick > m_stats.startTick ? tick - 1 : m_stats.startTick;  // always at least one tick back
    if (!retry && !probed && target < m_repair.floor) {
        if (m_repair.floor <= m_stats.startTick) {
            target = m_stats.startTick;
        } else {
            // Everything down to the limit was hopeless: allow one more
            // window, as far as an idea can still be checked against the spot.
            const uint64_t reach =
                (uint64_t)std::lround(std::min(kMaxWidenSeconds, kMaxRepairSeconds + (double)widenLevel()) * tps);
            const uint64_t earliest = m_repair.deathTick > reach ? m_repair.deathTick - reach : m_stats.startTick;
            const uint64_t want = m_repair.floor > m_stats.startTick + limit ? m_repair.floor - limit : m_stats.startTick;
            const uint64_t next = std::max(want, std::max(earliest, m_stats.startTick));
            if (next < m_repair.floor) {
                m_stats.escalations++;
                m_repair.floor = next;
                if (target < m_repair.floor) target = m_repair.floor;
                log("nothing works within the limit; looking back as far as tick %llu now", (unsigned long long)m_repair.floor);
            } else {
                // As far back as an idea can still be judged against the spot.
                target = m_repair.floor;
            }
        }
    }
    // No stop before where the game is (it is at the start, or it went back
    // for real as far as the floor): this tick is the stop, decided in place
    // below. It is the floor, so a verdict there that finds nothing widens the
    // spot and walks again (see escalate) instead of ending the search.
    if (target >= tick) {
        target = tick;
        m_repair.floor = std::max(m_repair.floor, tick);
    }

    if (!probed) {
        m_stats.probes++;
        // Remember that what was played from the target on led nowhere: any
        // idea starting the same way is skipped there from now on.
        const size_t idx = (size_t)(target - m_stats.startTick);
        if (idx < m_repair.failed.size()) {
            std::vector<TickInput> prefix(m_repair.failed.begin() + (std::ptrdiff_t)idx, m_repair.failed.end());
            // Only as far as the decision at this stop itself played: a longer
            // prefix runs into the next decisions' plans, and a trimmed one at
            // that, so no fresh idea here ever matched it and the same one was
            // picked again at every visit.
            const auto played = m_played.find(target);
            const int length = std::min<int>((int)prefix.size(), played != m_played.end() ? std::max(1, played->second.length)
                                                                                          : std::max(1, m_prefixLength));
            Tabu t{length, hashPrefix(prefix, length)};
            // In the dual part of a two-player level it is the pair of prefixes that led nowhere.
            if (idx < m_repair.failedPair.size() && m_repair.failedPair[idx] && idx < m_repair.failed2.size()) {
                std::vector<TickInput> prefix2(m_repair.failed2.begin() + (std::ptrdiff_t)idx, m_repair.failed2.end());
                t.hash2 = hashPrefix(prefix2, length);
                t.pair = true;
            }
            // Once each: every walk of a widened spot comes back to the stop,
            // and a copy per visit had every idea there hash its prefix again.
            auto& forbidden = m_tabu[target];
            auto forbid = [&forbidden](const Tabu& x) {
                for (const Tabu& y : forbidden) {
                    if (y.length == x.length && y.hash == x.hash && y.hash2 == x.hash2 && y.pair == x.pair) return;
                }
                forbidden.push_back(x);
            };
            forbid(t);
            if (played != m_played.end()) forbid(played->second);  // the idea as it was generated, before the trim
        }
        m_visits[target]++;

        if (target == tick) {
            // The stop is where the game is: decided from the real state, with
            // what failed from here forbidden above (in realtime the frame's
            // last ticks ran on past the death: back to it first).
            if (currentTick() > tick && rewindTo(tick)) return;
            if (m_probe.active) endProbe();
            m_decision = Decision{};
            m_pairSecondPass = false;
            m_plan.clear();
            m_plan2.clear();
            m_planIndex = 0;
            log("stop %d: nothing before tick %llu to go back to; deciding there again (%llu before the dead end, level %d)",
                m_repair.probe, (unsigned long long)tick,
                (unsigned long long)(m_repair.deathTick > tick ? m_repair.deathTick - tick : 0), widenLevel());
            m_phase = Phase::Deciding;
            return;
        }

        // The stop is looked at from the kept start first, in the
        // simulation; the game only goes back for real when there is
        // something to play there (or the start is out of reach).
        if (const Start* st = startAt(target); st && st->sim) {
            m_probe = Probe{};
            m_probe.active = true;
            m_probe.tick = target;
            m_probe.held = Trajectory::startHeld(*st->sim);
            m_probe.flying = Trajectory::startFlying(*st->sim);
            {
                auto* pll = PlayLayer::get();
                m_probe.pair = Trajectory::startCount(*st->sim) == 2 && pll && pll->m_levelSettings &&
                               pll->m_levelSettings->m_twoPlayerMode;
                m_probe.held2 = Trajectory::startHeld2(*st->sim);
                m_probe.flying2 = Trajectory::startFlying2(*st->sim);
            }
            bot->trajectory().useStart(st->sim);
            m_decision = Decision{};
            m_pairSecondPass = false;
            if (retry) {
                log("looking at tick %llu again (%llu before the dead end)", (unsigned long long)target,
                    (unsigned long long)(m_repair.deathTick - target));
            } else {
                log("stop %d: looking at tick %llu (%llu before the dead end)", m_repair.probe, (unsigned long long)target,
                    (unsigned long long)(m_repair.deathTick - target));
            }
            m_phase = Phase::Probing;
            return;
        }
    }
    m_stats.backtracks++;

    // Leaving the furthest point reached: keep its replay before it is cut.
    if (tick >= m_stats.bestTick) rememberBest();

    const uint64_t distance = tick - target;
    m_backtrackTarget = target;
    m_restepTo = target;
    m_expectReset = true;
    m_restorePending = true;
    m_restepping = false;
    m_wouldDie = false;

    // The latest stored frame at or before the target; the ticks from it to
    // the target are stepped again from the history once it is loaded.
    int stored = -1;
    for (int i = (int)pf.m_storedFrames.size() - 1; i >= 0; i--) {
        if (pf.m_storedFrames[(size_t)i].frame <= target && pf.m_storedFrames[(size_t)i].frame >= m_stats.startTick) {
            stored = i;
            break;
        }
    }
    if (stored >= 0) {
        const uint64_t landing = pf.m_storedFrames[(size_t)stored].frame;
        if (retry) {
            log("back %llu ticks to %llu again (%llu before the dead end)", (unsigned long long)distance, (unsigned long long)target,
                (unsigned long long)(m_repair.deathTick - target));
        } else {
            log("stop %d: back %llu ticks to %llu (%llu before the dead end)", m_repair.probe, (unsigned long long)distance,
                (unsigned long long)target, (unsigned long long)(m_repair.deathTick - target));
        }
        m_backtrackTarget = landing;
        updater.backwardsStep((int)(pf.m_storedFrames.size() - (size_t)stored));
    } else {
        // Further than the stored frames reach: the closest kept state.
        const Anchor* anchor = nullptr;
        for (auto it = m_anchors.rbegin(); it != m_anchors.rend(); ++it) {
            if (it->tick <= target) {
                anchor = &*it;
                break;
            }
        }
        if (!anchor && m_hasStartAnchor && m_startAnchor.tick <= target) anchor = &m_startAnchor;
        if (!anchor) {
            // Nothing kept at or before the stop (the start's own kept state
            // could not be made): the nearest stored frame after it instead, or,
            // with none before where the game is, this tick as the floor - so a
            // verdict that finds nothing widens the spot (see escalate) instead
            // of ending the search.
            int later = -1;
            for (int i = 0; i < (int)pf.m_storedFrames.size(); i++) {
                const uint64_t f = pf.m_storedFrames[(size_t)i].frame;
                if (f > target && f < tick && f >= m_stats.startTick) {
                    later = i;
                    break;
                }
            }
            if (later >= 0) {
                const uint64_t landing = pf.m_storedFrames[(size_t)later].frame;
                log("stop %d: nothing kept at or before tick %llu; back to the stored frame at %llu instead", m_repair.probe,
                    (unsigned long long)target, (unsigned long long)landing);
                m_backtrackTarget = landing;
                m_restepTo = landing;
                updater.backwardsStep((int)(pf.m_storedFrames.size() - (size_t)later));
                m_phase = Phase::Restoring;
                return;
            }
            m_expectReset = false;
            m_restorePending = false;
            m_restepping = false;
            m_repair.floor = std::max(m_repair.floor, tick);
            if (currentTick() > tick && rewindTo(tick)) return;  // realtime ran on past the death: back to it first
            if (m_probe.active) endProbe();
            m_decision = Decision{};
            m_pairSecondPass = false;
            log("stop %d: nothing kept at or before tick %llu and no stored frame before tick %llu; deciding there (level %d)",
                m_repair.probe, (unsigned long long)target, (unsigned long long)tick, widenLevel());
            m_phase = Phase::Deciding;
            return;
        }
        m_backtrackTarget = anchor->tick;
        log("stop %d: back to the kept state at %llu (%llu before the dead end)", m_repair.probe,
            (unsigned long long)anchor->tick, (unsigned long long)(m_repair.deathTick - anchor->tick));
        const SavedCheckpoint* state = &anchor->state;
        updater.scheduleFrozenFunction([state](float) {
            auto* bot = Bot::get();
            auto* pl = PlayLayer::get();
            if (!pl) return;
            auto& fix = bot->practiceFix();
            fix.clearStoredFrames();
            fix.m_isBackstep = true;
            fix.resetWithState(*state);
        });
    }
    m_phase = Phase::Restoring;
}

// GucciBot (2026-10-22, docs/ROUTE_ENGINE_PLAN.md step 1a): a rewind loads a
// checkpoint, and GD arms its anticheat spike again with it. Until GD's own
// destroyPlayer has had the spike, every collision pass that touches it ends
// before PlayerObject::postCollision - where GD launches the player off the
// top of a slope - so the first ticks played again after a rewind lost their
// launch: Deadlocked's ball left the ramp at tick 5250 the first time
// (ret=0, postCollision ran) and not after the rewind to 5248 (ret=1, it did
// not), and the game and the simulation parted there. Handing GD the spike
// once, before anything is played again, puts the re-stepped ticks where a
// cold replay would have them.
// How GD 2.2081 does it (read from the game, 2026-10-22): resetLevel clears
// PlayLayer::m_damageVerified (not in practice mode); while it is clear,
// updateVerifyDamage puts the spike on player 1 at the top of every step,
// before the player's update and collision pass; destroyPlayer with the spike
// only sets the flag and returns, wherever the spike is, and never kills (it
// returns first when player 1 is locked or the player has died). So the flag
// is set here, through GD's own destroyPlayer, before anything is stepped:
// the spike then stays where it was, off the player. (-ft guarded this on the
// spike touching the player, which it never is between a rewind and the next
// step - that made it do nothing.)
void AbsensePathfinder::settleAnticheatSpike() {
    auto* pl = PlayLayer::get();
    if (!pl || !pl->m_anticheatSpike || !pl->m_player1 || pl->m_player1->m_isDead) return;
    if (pl->m_damageVerified) return;  // nothing re-armed it (practice mode, or no reset)
    m_settlingSpike = true;
    pl->destroyPlayer(pl->m_player1, pl->m_anticheatSpike);
    m_settlingSpike = false;
    m_stats.spikeSettles++;
}

void AbsensePathfinder::noteSpike(uint64_t frame) {
    if (m_settlingSpike) {
        if (m_spikeLines++ < 100) log("anticheat spike handed to GD after a rewind (frame %llu)", (unsigned long long)frame);
        return;
    }
    m_spikeInPass = true;  // the collision pass running now met it
    m_stats.spikeMet++;
    if (m_spikeLines++ < 100) log("anticheat spike met in a collision pass (frame %llu)", (unsigned long long)frame);
}

void AbsensePathfinder::noteSpikePass(bool player2, uint64_t frame) {
    m_stats.spikePasses++;
    if (m_spikePassLines++ < 100)
        log("the anticheat spike ended player %d's collision pass early at frame %llu (no postCollision: no slope launch)",
            player2 ? 2 : 1, (unsigned long long)frame);
}

void AbsensePathfinder::finishRestore() {
    const auto t0 = std::chrono::steady_clock::now();
    const double realBefore = m_stats.secondsReal;
    struct RestoreTimer {
        Stats& st;
        std::chrono::steady_clock::time_point at;
        double realBefore;
        ~RestoreTimer() {
            st.secondsReal = realBefore;  // the re-stepped ticks are part of going back
            st.secondsRestore += secondsSince(at);
        }
    } restoreTimer{m_stats, t0, realBefore};
    if (!m_restepping) {
        Bot::get()->trajectory().realStateChanged();  // the game was put back: the player is another state
        settleAnticheatSpike();
    }
    uint64_t tick = currentTick();
    if (!m_restepping && (tick > m_backtrackTarget + 2 || tick + 2 < m_backtrackTarget)) {
        log("restore landed at %llu instead of %llu", (unsigned long long)tick, (unsigned long long)m_backtrackTarget);
    }
    // From the stored frame to the tick that was asked for: the same inputs
    // again (they are real ticks, recorded like the first time).
    // Landing on a kept state puts this hundreds to thousands of whole game
    // ticks short of the stop, each one a scheduler update over the whole
    // level and a kept start: one indivisible lump of hundreds of
    // milliseconds, with nothing drawn in it. It is cut at the slice's
    // deadline and carried on next frame, with the phase left at Restoring so
    // nothing below runs until the last tick is done - the same thing the
    // Committing phase already does when the budget runs out mid-plan.
    if (m_restepTo > tick && PlayLayer::get()) {
        auto* pl = PlayLayer::get();
        if (!m_restepping) dropStartsAfter(tick);
        m_restepping = true;
        bool firstStep = true;  // always at least one, or nothing would ever get done
        while (currentTick() < m_restepTo && pl->m_player1 && !pl->m_player1->m_isDead && !pl->m_playerDied) {
            if (!firstStep && std::chrono::steady_clock::now() >= m_deadline) {
                m_wouldDie = false;
                return;  // still Phase::Restoring: the next slice carries on from here
            }
            firstStep = false;
            const size_t idx = (size_t)(currentTick() - m_stats.startTick);
            const TickInput in = idx < m_history.size() ? m_history[idx] : TickInput{0, playerHeld()};
            applyInput(in);
            if (idx < m_history2.size() && separateNow()) applyInput(m_history2[idx], true);
            m_wouldDie = false;
            stepGame();
            if (m_wouldDie) {
                // The game did not agree with itself; decide from here. Not a
                // kept death (pffix): the first pass, the one a macro plays
                // from the start, lived through this tick with these inputs;
                // only the restored game died.
                log("going back: the same inputs died at tick %llu this time (the first pass lived); deciding "
                    "from there",
                    (unsigned long long)currentTick());
                break;
            }
            keepStart();
        }
        m_wouldDie = false;
        tick = currentTick();
    }
    m_restepping = false;
    // Back before the kept death: the tick that dealt it runs again (pffix).
    if (tick < m_deathKept) m_deathKept = UINT64_MAX;
    const size_t idx = (size_t)(tick > m_stats.startTick ? tick - m_stats.startTick : 0);
    if (m_history.size() > idx) m_history.resize(idx);
    if (m_history2.size() > idx) m_history2.resize(idx);
    if (m_historyPair.size() > idx) m_historyPair.resize(idx);
    dropAnchorsAfter(tick);
    dropStartsAfter(tick);
    dropLessonsAfter(tick);  // the path from here changes: nothing past here is learned
    std::erase_if(m_played, [tick](const auto& e) { return e.first > tick; });  // those decisions are void
    std::erase_if(m_routeChoices, [tick](const RouteChoice& r) { return r.tick > tick; });  // ... and what they did about the route
    std::erase_if(m_forks, [tick](const Fork& f) { return f.tick > tick; });  // GucciBot (pf_fork_jump): ... and the forks it passed
    m_forkPrevX = -1.0e30f;
    m_plan.clear();
    m_plan2.clear();
    m_planIndex = 0;
    m_planTrace.clear();  // the plan is gone with it: a decision made ahead appends its trace to what is here
    m_wouldDie = false;
    m_pairSecondPass = false;
    if (m_probe.found && m_probe.tick == tick && !m_probe.plan.empty()) {
        // Back where the probe found a way on: play it.
        m_plan = std::move(m_probe.plan);
        m_plan2 = std::move(m_probe.plan2);
        m_planTrace = std::move(m_probe.trace);
        m_planIndex = 0;
        m_lastReplanTick = tick;
        m_planMadeAt = tick;
        // A try played to let the game speak stays one: reset here, its death
        // was "not seen", filed as a phantom, and the killer never confirmed.
        m_planKnownDeath = m_probe.knownDeath;
        m_stats.lastDecision = m_probe.decision;
        if (m_probe.hasLesson) m_lessons.push_back(std::move(m_probe.lesson));  // after the drop above: the stale ones are gone
        m_probe = Probe{};
        m_aheadFailed = false;  // a plan of its own: the decision about its end is worth making again
        m_aheadWait = AheadWait{};
        if (m_repair.active) resumeFrom(tick);
        m_phase = Phase::Committing;
        // Realtime: the game plays this plan on its own clock too, and the
        // next decision is made about its end meanwhile.
        if (SLSettings::get()->pathfinder.smooth && !m_live && m_planIndex < m_plan.size()) goLive();
        return;
    }
    m_probe = Probe{};
    // Decided from the real state from here. A probe that ended without
    // endProbe (the "nothing lasts even a tick" verdict used to) left its kept
    // start in use, and every run of the decision below started there. (A
    // decision made ahead keeps its own start: the rewind was for it.)
    if (!m_ahead.active) Bot::get()->trajectory().useStart(nullptr);
    // A start that moved back has no kept state of its own yet: this is it.
    if (!m_hasStartAnchor) keepAnchor();
    // ... and no kept start either (the restep keeps one per tick it steps,
    // and it did not step): without one the stop at this tick is never looked
    // at in place but always gone back to for real.
    if (!startAt(tick)) keepStart(tick);
    m_phase = Phase::Deciding;
}

void AbsensePathfinder::saveResult() {
    auto* gb = gucci::GucciEngine::get();
    auto& rs = Bot::get()->replaySystem();
    const bool named = !userMacroName(PlayLayer::get()).empty();
    std::string name;
    auto path = gucciMacroPath(PlayLayer::get(), "", name);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    // GucciBot (2026-11-16): the user's name, but its file is another macro
    // (not the one this run carried on from): numbered past it too, so both
    // are kept, as Save would ask (tools/save_target.hpp).
    const bool ownFile = !rs.m_savedFrom.empty() && std::filesystem::equivalent(path, rs.m_savedFrom, ec);
    if (!named || (std::filesystem::exists(path, ec) && !ownFile)) {
        // A name of our own: numbered past any macro already called that,
        // rather than over it (the classic Pathfinder does the same).
        const std::string base = name;
        const std::string ext = gucci::pathToString(path.extension());
        for (int n = 2; std::filesystem::exists(path, ec); ++n) {
            name = fmt::format("{} {}", base, n);
            path = gb->getReplayDir() / gucci::pathFromUtf8(name + ext);
        }
    } else if (gb->replayBackupsEnabled) {
        rs.backupExisting(path);
    }
    // The Macro tab shows (and saves to) this name from now on.
    gb->replayName = name;
    g_resultName = name;
    if (auto* pl = PlayLayer::get(); pl && pl->m_level) g_resultLevel = pl->m_level->m_levelName;
    rs.save(path);
    log("saved %s", gucci::pathToString(path.filename()).c_str());
    // On the page too, as saveFurthest says its file: the toast is gone in a
    // few seconds, and a run left alone finishes unseen (11-16 new-user pass).
    m_stats.message += " - macro saved as \"" + name + "\"";
    Notification::create(fmt::format("Macro saved as \"{}\"", name), NotificationIcon::Success)->show();
}
