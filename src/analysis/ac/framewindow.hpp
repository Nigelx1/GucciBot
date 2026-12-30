#ifndef ANALYSIS_FRAMEWINDOW_HPP
#define ANALYSIS_FRAMEWINDOW_HPP

#include <cocos2d.h>

#include <algorithm>
#include <chrono>
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "lstar.hpp"
#include "middle_scan.hpp"
#include "shim.hpp"
#include "sound.hpp"
#include "steer.hpp"
#include "visual/hit.hpp"

class PlayLayer;
class CheckpointObject;

struct FrameWindowMark {
    uint32_t frame = 0;
    int window = 0;
    int64_t low = 0;
    int64_t high = 0;
    bool clampedByNeighbour = false;
    bool unbounded = false;
    // GucciBot (2026-10-23): Calculate's count stopped at Max Window, so the
    // window is at least `window` (drawn N+; L* takes it at that), and low..high
    // is where the count stopped, one side only. A window typed by hand over it
    // leaves this set for Clear to go back to: read it with !manual.
    bool wide = false;
    float subframe = 0.f;
    bool hidden = false;
    bool player2 = false;
    bool release = false;
    bool desynced = false;
    float percent = 0.f;
    bool cbf = false;
    bool bufferAssisted = false;
    // GucciBot (2026-11-10): Ship Steering. Some counted shift of this ship
    // input lived only because it could be steered back onto the line, and
    // how many did. Written to the results only when set.
    bool steered = false;
    int steerSaved = 0;
    // The plain band (the count without steering) of a steered mark, for the
    // Suggest and dependent passes, which never steer: they move the input
    // before a click across it, not across the steered band. In memory only
    // (those passes run on this run's marks).
    bool havePlain = false;
    int64_t plainLow = 0;
    int64_t plainHigh = 0;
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
    cocos2d::CCPoint position{};
    float dependent = 0.f;
    float dependentMin = 0.f;
    float dependentMax = 0.f;
    // GucciBot (2026-10-23): with a ~N (dependent), the share of the input
    // before's alignments at which this one can still be hit; ~N is the
    // average over those. 0: no ~N, or one from before this was kept.
    float dependentCoverage = 0.f;
    // GucciBot: Juice's Alignment-Independent count, for a suspicious click
    // only (see beginSuggestPass): its window taken over every alignment of
    // the input before it. 0 = no suggestion. Calculate's count stays
    // `window`; the frame editor flags this ("my suggestion is x frames").
    // suggestAlignments 1: the one before stayed, only the input after it moved.
    float suggestion = 0.f;
    int suggestAlignments = 0;
    float suggestCoverage = 0.f;
    // Its window goes as far as the search looks: this wide, or wider.
    bool suggestAtLeast = false;
    // GucciBot: a window typed by hand (Manual Frame Windows, Juice's idea),
    // and Calculate's own count under it, which Clear goes back to. A hand
    // entry survives the next Calculate run.
    bool manual = false;
    bool hadAuto = false;
    int autoWindow = 0;
    float autoSubframe = 0.f;
    bool autoCbf = false;
    // GucciBot (2026-12-27): what the click hits just before its window and
    // just after it, for the total difficulty. `hitsKnown`: counted by a build
    // that notes them, and as far as the total needs (fwstore::enoughForTotal).
    gucci::visual::Hit hits[2];
    bool hitsKnown = false;
};

struct FrameWindowMessage {
    std::string text;
    int startIndex = 0;
    int span = 1;
    float scale = 0.6f;
    float offsetY = 60.f;
    bool enabled = true;
};

class FrameWindowAnalyzer {
   public:
    // GucciBot (2026-11-10): Steer is Ship Steering's leg (beginSteerLeg).
    enum class ShiftMode { Retime, Buffer, Steer };

    static constexpr int MAX_SWEEP = 32;
    static constexpr int MIN_HORIZON = 12;
    static constexpr float POSITION_EPSILON = 0.0005f;
    static constexpr int IMPOSSIBLE_SWEEP_TICKS = 3;
    static constexpr int MAX_RESYNC_FAILURES = 2;
    static constexpr int64_t DEAD_RUN_MARGIN = 2;
    static constexpr int64_t MAX_CBF_SLOTS = 134217728;
    static constexpr int64_t MAX_CBF_HZ = 32000000000LL;
    static constexpr long MAX_SETUP_COMBOS = 20000;
    static constexpr int64_t MAX_RESOLVABLE_SLOTS = 524288;

    enum class Algorithm : int {
        TimeBased = 0,
        RecoveryRange = 1,
    };

    struct Report {
        bool ok = false;
        std::string message;
    };

    Report start(PlayLayer* pl);
    Report startRange(PlayLayer* pl, uint32_t from, uint32_t to);

    // GucciBot (2026-11-15): Continue from where it stopped (a user's ask: a
    // 7-hour run that stopped at about 85% and was saved with its windows).
    // Where the loaded macro's windows run out: the first click with no
    // window, how many clicks have one and how many don't. `valid` when some
    // do and some don't. Releases aren't counted here: Calculate leaves most
    // of them out on purpose (the release filter), so a release without a
    // window says nothing about where a run stopped.
    struct ResumePoint {
        bool valid = false;
        uint32_t frame = 0;  // the first click with no window
        int number = 0;      // which click that is, from 1 (as Every input numbers them)
        int counted = 0;     // clicks with a window
        int left = 0;        // clicks without one
        // The windows from `frame` on are an older run's, which the run that
        // stopped was counting again (recountFrom): they're counted again too.
        bool recount = false;
    };
    // Worked out again only when the windows or the macro's inputs change (the
    // Calculate page asks every frame).
    ResumePoint resumePoint(PlayLayer* pl) const;
    // A run over every input without a window, from that click on, that
    // keeps every window already there (typed ones too).
    Report startResume(PlayLayer* pl);
    // GucciBot (2026-12-27): the middle path: every input moved to the middle
    // of its window, front to back. It counts nothing and leaves the macro and
    // its windows as they are; the moved inputs' frames are there to take
    // once it's over (takeMiddle; empty when it didn't work out).
    Report startMiddle(PlayLayer* pl);
    bool middleRunning() const { return m_running && m_mid.on; }
    bool middleEnded() const { return m_midEnded; }
    std::vector<uint32_t> takeMiddle() {
        m_midEnded = false;
        return std::exchange(m_midLine, {});
    }
    // The last run's results hold every window from before it that it didn't
    // count again: a range or a Continue that finished or was stopped, or any
    // run stopped short (Cancel, leaving the level, the time cap, a replay
    // that can't go on), whose inputs past the stop keep their old windows.
    // So it can be saved without losing any. Never one whose capture died.
    bool lastRunKeptOthers() const { return m_lastKeptOthers; }
    // GucciBot (2026-11-15): where a whole run over older windows stopped
    // (UINT32_MAX: none). The windows from this frame on are the older run's,
    // which Continue counts again; saved in the windows file ("recountFrom").
    uint32_t recountFrom() const { return m_recountFrom; }
    // GucciBot (2026-11-15): these windows came from a file written by
    // 2.0.0-beta.5 or older (its marks have no "wide" key) and some carry the
    // player-2 flag. In a 1-player level those builds measured such a click
    // on player 2, who isn't there, so ship and wave clicks were counted as
    // cube clicks (fixed 2026-10-23, cf168a3). Kept in the file
    // ("olderP2Count") until a whole run counts every input again.
    bool olderP2Count() const { return m_olderP2Count; }
    // GucciBot (2026-11-17): GD 2.2091's own Ignore Damage (editor levels
    // only) was on while a run counted these windows, so deaths didn't kill
    // and they aren't legit. Seen once a drawn frame while a run counts
    // (tick); every run keeps the earlier mark. Saved in the windows file
    // ("gdIgnoreDamage") until a whole run counts every input again without it.
    // Only the 2.2091 file sets it: 2.2081 has no Ignore Damage.
    bool gdIgnoreDamage() const { return m_gdIgnoreDamage; }
    // Changes whenever a running run has counted more, for the windows file
    // written while it runs (GucciEngine::keepRunningWindows).
    uint64_t runStamp() const {
        return (static_cast<uint64_t>(m_results.size()) << 40) ^
               (static_cast<uint64_t>(m_index) << 8) ^ static_cast<uint64_t>(m_stageId);
    }

    struct PlayheadInput {
        bool valid = false;
        uint32_t frame = 0;
        bool player2 = false;
        bool release = false;
        int number = 0;
        int mark = -1;
    };

    PlayheadInput playheadInput() const;
    void applyLabel(int window, float cbf);
    // GucciBot: the same label on a given input (its frame, player and kind;
    // `mark` its result, or -1), so a click can be labelled from a list.
    void applyLabelTo(PlayheadInput const& in, int window, float cbf);
    // GucciBot (2026-10-23): these inputs' windows removed at once, typed
    // ones too (the Every input table's page delete): one window an input,
    // the first one left at its frame, player and kind. Nothing while a run
    // is on. Returns how many went.
    size_t eraseMarks(std::vector<PlayheadInput> const& inputs);
    // How many windows eraseMarks would remove now, for its confirm.
    size_t countMarks(std::vector<PlayheadInput> const& inputs) const;
    // GucciBot: every input that can be measured, in order (releases when
    // `releases`), each with its result if it has one -- the rows of the
    // Manual Frame Windows table.
    std::vector<PlayheadInput> allInputs(bool releases) const;
    Report testPlayhead(PlayLayer* pl, int count);
    void tick(PlayLayer* pl);
    void cancel();
    void render(PlayLayer* pl);
    void updateProgressOverlay(PlayLayer* pl);
    // GucciBot (2026-10-23): the Leg Trail (anticroom's, antics-counter
    // beta.5/beta.6) drawn in the level, once a drawn frame, beside the
    // progress overlay. Removes itself when no run is drawing one.
    void updateLegTrail(PlayLayer* pl);

    bool running() const { return m_running; }
    // Another number whenever the windows have changed.
    uint32_t generation() const { return m_generation; }
    // True only during the capture pass -- the run that establishes the
    // macro's ground truth. Exposed so the slope log can tag those frames
    // CALC and be diffed against a PLAY run frame for frame.
    bool capturing() const;

    bool armsTicks() const { return m_running && !m_subtickMacro; }

    // GucciBot (2026-11-15): while a run counts, it moves the macro's inputs
    // to test them. This puts the macro's own timing (what the run's end puts
    // back) on a copy of its actions, for a save mid-run
    // (GucciReplaySystem::save). False when no run has them moved.
    bool unshiftedTiming(std::vector<slc::Action>& actions) const;

    // GucciBot (2026-10-23): this run counts with the 2-player fixes (the
    // switch as it was when the run started) in a 2-player level. The replay
    // then hands out actions in frame order (dispatchesByFrame).
    bool countsByPlayer() const {
        return m_running && m_twoPlayer && m_twoPlayerLevel;
    }
    // GucciBot (2026-12-22): the replay hands out actions in frame order, not
    // in the macro's own (GucciReplaySystem::m_dispatchOrder, kept by
    // syncDispatch): for a macro with TPS changes too, in any level, or with
    // changes of a player's hitbox (2026-12-28). A test moves clicks and never
    // those, so one that moved a click past a change left the change behind it
    // in the macro: its tick was gone when its turn came, and neither it nor
    // any later click was played.
    bool dispatchesByFrame() const {
        return this->countsByPlayer() || (m_running && m_fixedEvents);
    }
    // ...and the macro has no sub-tick offsets of its own, so a CBF split is
    // armed for the measured player alone (cbf::Engine::arm's `player`).
    bool splitsByPlayer() const {
        return this->countsByPlayer() && !m_subtickMacro;
    }
    // GucciBot (2026-10-23): the 2-player fixes are on for this run, in any
    // level.
    bool twoPlayerFixes() const { return m_running && m_twoPlayer; }

    // GucciBot (2026-11-10): Ship Steering, for the playback hook
    // (processQueuedButtons). steering(): a steer leg is running and hasn't
    // handed back. steerSwallows(k): action k is one of the measured player's
    // inputs the steering holds back (the gate). steerTapFlag(): the player-2
    // flag of this tick's tap, or -1. takeSteerTap(): the tap to queue, given
    // whether one of that player's recorded inputs went through this tick
    // (then the tap is dropped and logged; it never should).
    bool steering() const { return m_running && m_steer.armed && !m_steer.handedBack && !m_steer.lost; }
    bool steerSwallows(size_t actionIndex) const;
    int steerTapFlag() const { return this->steering() && m_steer.pending >= 0 ? (m_steer.flag ? 1 : 0) : -1; }
    std::optional<bool> takeSteerTap(bool recordedSameTick);

    bool returning() const { return m_trip.active; }
    uint32_t returnFrame() const { return m_trip.frame; }
    float returnProgress() const;
    void stopReturn();

    // GucciBot (2026-12-27): every window here (typed ones aside) says what
    // ends it (FrameWindowMark::hits).
    bool hitsKnown() const;

    bool isRestoring() const { return m_restoring; }
    bool onSuppressedDeath(cocos2d::CCNode* player, cocos2d::CCNode* killer);

    void notePress(uint32_t frame, bool player2, bool splittable,
                   bool onGround, double yVelocity);
    uint32_t legPressFrame() const { return m_legPressFrame; }
    // GucciBot (2026-12-22): GD has just taken a jump release from a button
    // side (`side2`: player 2's) in the capture pass, and whether it ended a
    // dash orb's dash (hook_gjbasegamelayer.cpp, passButton).
    void noteRelease(bool side2, bool endedDash);

    // GucciBot (2026-10-23): one physics tick of a test run, for the Leg
    // Trail. From the engine's settled point, every tick: a batched step only
    // comes back to the analyzer every few dozen ticks, and a line through
    // those would cut across every jump. Nothing unless a leg is being drawn.
    void noteLegTick(GJBaseGameLayer* pl) {
        if (m_legOpen) this->recordLegTick(pl);
    }

    int displayWindow(FrameWindowMark const& mk) const;
    bool cameraLocked() const;
    bool hideSpawnEffects() const;
    void setCameraTarget(cocos2d::CCPoint p);
    cocos2d::CCPoint cameraPoint();

   private:
    void reassertHeldButtons(uint32_t frame);
    void settleAnticheatSpike();

    static constexpr size_t PLAYER_BYTES = sizeof(PlayerObject);
    std::vector<unsigned char> m_snapP1;
    long long m_stateDiffRestores = 0;
    long long m_stateDiffCachedOnly = 0;
    long long m_stateDiffReal = 0;
    void captureStateBytes(PlayLayer* pl);
    void reportStateDiff(PlayLayer* pl);
    void hardResetToStart();
    bool m_triedHardReset = false;
    bool m_noclip = false;
    bool m_noclipNextAdvance = false;
    std::vector<cocos2d::CCPoint> m_capturePath;
    // GucciBot (2026-11-10): Ship Steering's recorded line, per frame of the
    // capture pass, for player 1 and player 2 (steer.hpp). Filled where
    // m_capturePath is; nothing reads it with steering off.
    std::vector<gucci::steer::LinePoint> m_line[2];
    void recordLine(PlayLayer* pl, uint32_t frame);
    // The steer leg's state (cleared by clearSteer).
    struct Steer {
        bool armed = false;
        bool handedBack = false;  // back on the line (or forced): the recording plays the rest
        bool lost = false;        // stopped where it can't go on: the leg is lost
        bool reordered = false;   // run straight after Retime (the side already had a save)
        bool noHandback = false;  // the x guard looked the line up by x
        uint32_t react = 0;
        // GucciBot (2026-11-16): end is the frame the steering hands back by
        // at the latest (the tick after the plain leg's end); target is where
        // the leg ends, the next click's own leg end (Antic's Counter
        // beta.17's end and target).
        uint32_t end = 0;
        uint32_t target = 0;
        uint32_t handback = 0;
        int line = 0;      // m_line index of the measured player
        bool flag = false; // the sample's player-2 flag, for the taps
        int dwell = 1;
        int look = 1;
        int reactTicks = 0;
        double tps = 240.0;
        uint32_t lastChange = 0;  // the label of the last hold change
        int pending = -1;         // this tick's tap: 1 press, 0 release
        uint32_t pendingAt = 0;
        int taps = 0;
        int ticks = 0;
        std::string forced;
        std::vector<char> gate;   // by action index
        gucci::steer::Model model;
    } m_steer;
    bool m_steerOn = false;
    int m_steerReactMs = 100;
    bool m_steerTried = false;               // this shift has had its steer decision
    uint32_t m_steerRetimeDeath = UINT32_MAX;  // the shift's Retime leg died here
    uint32_t m_steerRetimeTarget = 0;
    bool m_steerNominalDiverged = false;
    // The plain band (what the sweep had when a side's first steer save
    // came): the entry sweep and the sub-tick probe go by it, so steering
    // never changes them.
    bool m_steerSavedNeg = false;
    bool m_steerSavedPos = false;
    int64_t m_plainLow = 0;
    int64_t m_plainHigh = 0;
    int64_t m_steerCounted = 0;
    int m_steerSaves = 0;
    bool m_haveSteeredMark = false;
    FrameWindowMark m_steeredMark;
    struct SteerTotals {
        long armed = 0, shortLegs = 0, early = 0, nomodel = 0, skipped = 0;
        long saved = 0, lost = 0, handbacks = 0, forced = 0, taps = 0;
        long ticks = 0, reordered = 0, wider = 0;
    } m_steerTot;
    void clearSteer();
    // GucciBot (2026-11-16): the measured input's click (the input, its own
    // release, a same-tick click's other actions), which a steer leg moves
    // like Retime; the rest of the tail waits for the handback.
    bool inSteerClick(size_t k, size_t ai, size_t rel) const;
    bool beginSteerLeg(bool reordered);
    void deadShift();
    void steerDecide(PlayLayer* pl);
    void noteSteerSave();
    int64_t plainLow() const { return m_steerSavedNeg ? m_plainLow : m_low; }
    int64_t plainHigh() const { return m_steerSavedPos ? m_plainHigh : m_high; }
    int64_t plainValid() const { return m_validCount - m_steerCounted; }
    bool m_pathDiverged = false;
    int m_resyncFailures = 0;
    bool m_resyncGaveUp = false;
    int64_t m_fine = 1;
    // GucciBot (2026-12-27): what the input being measured hits (noteHit):
    // this shift's, then the nearest one before it and after it and how many
    // ticks off that was.
    void noteHit(cocos2d::CCNode* killer, PlayerObject* player);
    void keepHit(bool survived);
    gucci::visual::Hit m_legHit, m_hits[2];
    double m_hitOff[2] = {1e9, 1e9};
    bool m_forTotal = false;  // this run counts as far as the total needs
    double m_baseTps = 240.0;
    int64_t m_coarseWindow = 0;
    int m_coarseBufferSurvivors = 0;
    bool m_captureNoclip = false;
    cocos2d::CCPoint m_camFrom{};
    cocos2d::CCPoint m_camTo{};
    std::chrono::steady_clock::time_point m_camStart{};
    bool m_camHasTarget = false;

    uint32_t m_captureDeathFrame = UINT32_MAX;
    std::vector<uint32_t> m_captureDeaths;

    static constexpr size_t MAX_CAPTURE_DEATHS = 256;
    void noteCaptureDeath(uint32_t frame);
    uint32_t captureDeathInSpan() const;
    bool captureDiedInSpan() const;
    bool m_forceFullSweep = false;
    ShiftMode m_shiftMode = ShiftMode::Retime;
    bool m_bufferTried = false;
    int m_bufferSurvivors = 0;

   public:
    float progress() const;
    size_t progressIndex() const { return m_index; }
    size_t progressTotal() const { return m_total; }
    // GucciBot (2026-11-15): the progress the probing started at (0 for a
    // whole run; a Continue starts where the last run stopped), for a time to
    // go taken from this run's own pace.
    float progressStart() const {
        return m_total && m_index >= m_probeStartIndex
                   ? static_cast<float>(m_probeStartIndex) / static_cast<float>(m_total)
                   : 0.0f;
    }
    std::string const& status() const { return m_status; }
    // GucciBot (2026-12-29): how many times faster than the level itself the
    // run has gone so far (0 in its first second), and status() with it.
    double speed() const;
    std::string statusLine() const;
    // GucciBot: seconds since the run started (0 when none is running).
    double elapsedSeconds() const {
        return m_running ? std::chrono::duration<double>(std::chrono::steady_clock::now() - m_runStart).count() : 0.0;
    }
    // GucciBot (2026-11-18): a rough time to go while the inputs are probed:
    // this probe stage's own time per input so far (from the end of its first
    // input), times the inputs it has
    // left (the passes after it, ~N and suggestions, aren't counted). False
    // until two inputs of the stage are done. `capped`: the time cap
    // stops the run first, and `seconds` is the time until it does.
    bool probeTimeLeft(double& seconds, bool& capped) const;
    // GucciBot: whether the last run finished cleanly, for the page to show
    // its result as a note or a warning after the run.
    bool lastRunOk() const { return m_lastOk; }
    // Whether Cancel, or leaving the level, ended it.
    bool lastRunStopped() const { return m_stoppedByPlayer; }
    // The game is closing: what the middle path kept of it goes now, while
    // there is one.
    void letGo() {
        m_mid.spots.clear();
        m_mid.trial = {};
    }
    std::string const& stage() const { return m_stage; }

    void clearDisplay() { this->resetDisplay(); }

    std::vector<FrameWindowMark> const& results() const { return m_results; }
    double resultsTps() const { return m_resultsTps > 0.0 ? m_resultsTps : 240.0; }
    // `every`: also the clicks whose band isn't shown, which L* leaves out (for
    // the level's total difficulty: visual/total.hpp).
    std::vector<lstar::Input> precisionInputs(bool cbf = true, bool every = false) const;
    std::string describe() const;
    // GucciBot (2026-11-15): Share my windows (ui/share). The band a mark is
    // counted in on the in-level legend (nullptr: the legend doesn't count
    // it: desynced, unbounded, hidden, or in no band shown), as recountUpTo
    // counts; and the legend's bands (hudBands: the user's shown bands, or
    // NaN GD's under Default Look) with each one's count over the whole macro.
    FrameWindowTier const* legendTierFor(FrameWindowMark const& mk) const;
    // GucciBot (2026-11-16): legend groups. The legend row a band is counted
    // on: the id of the first shown band in its group (its own id when it has
    // no group, or isn't shown). legendTotals has one entry per row, the
    // group's name as the band's label.
    int legendRowOf(int tierId) const;
    std::vector<std::pair<FrameWindowTier, int>> legendTotals() const;
    std::vector<FrameWindowMark>& editResults() { return m_results; }
    std::vector<FrameWindowMessage>& messages() { return m_messages; }
    void markEdited() {
        m_generation++;
        this->resetDisplay();
    }
    static std::vector<std::pair<std::string, cocos2d::ccColor3B>> parseColored(
        std::string const& text);
    int measuredCount() const { return m_measured; }
    int skippedCount() const { return m_skipped; }
    int desyncCount() const { return m_desynced; }

    // While a run counts, this writes what the run would leave if it stopped
    // now (runSnapshot), and nothing when its capture died (pinned windows).
    // Through a temporary file and a rename, so the file is never half there.
    bool saveResults(std::filesystem::path const& path) const;
    bool loadResults(std::filesystem::path const& path);

    void clear() {
        m_results.clear();
        m_messages.clear();
        m_recountFrom = UINT32_MAX;
        m_olderP2Count = false;
        m_gdIgnoreDamage = false;
        m_measured = 0;
        m_skipped = 0;
        m_desynced = 0;
        m_filtered = 0;
        m_generation++;
    }

    static cocos2d::ccColor3B colorForWindow(int window);

    void checkCaptureAgainstTrail(PlayLayer* pl, uint32_t frame);
    struct MarkerNode {
        cocos2d::CCNode* m_node = nullptr;
        cocos2d::CCPoint m_world{};
        // GucciBot: a jump inside a mirror portal's flip (see cullOffscreen):
        // where on screen the player was drawn when it came, and how far the
        // flip had got (-1: not one of those).
        cocos2d::CCPoint m_start{};
        float m_flipFrom = -1.f;
        bool m_flipIn = true;
    };
    void noteFlipMarker(PlayLayer* pl, FrameWindowMark const& mk);
    std::vector<MarkerNode> m_markerNodes;

    cocos2d::CCNode* markerContainer(PlayLayer* pl);
    void trackMarker(cocos2d::CCNode* node, cocos2d::CCPoint world);
    void dropMarkers();

    void resetDisplay();
    // The band a window goes in (analysis/ac/band_pick.hpp): the first band
    // holding it, or for a sub-tick value in a gap between two bands the band
    // below (Nigel's D13). `whole` is its whole count, `value` the number the
    // marker prints (a sub-tick or ~ value, else the same).
    FrameWindowTier const* tierForValue(int whole, double value) const;
    // `value` rounded to the places a marker prints (band_pick's `shown`).
    double shownValue(double value) const;
    static std::string formatWindow(int window);

    SLValuePtr<bool> m_statePlayerDiff = SLValue<bool>::create(
        "framewindow.state_player_diff",
        &SLSettings::get()->frameWindow.statePlayerDiff);
    SLValuePtr<bool> m_analysisOverlay = SLValue<bool>::create(
        "framewindow.analysis_overlay",
        &SLSettings::get()->frameWindow.analysisOverlay);
    SLValuePtr<bool> m_verbose = SLValue<bool>::create(
        "framewindow.verbose", &SLSettings::get()->frameWindow.verbose);
    SLValuePtr<bool> m_showMarkers = SLValue<bool>::create(
        "framewindow.show_markers",
        &SLSettings::get()->frameWindow.showMarkers);
    SLValuePtr<int> m_stepBatch = SLValue<int>::create(
        "framewindow.step_batch", &SLSettings::get()->frameWindow.stepBatch);
    SLValuePtr<bool> m_showTiming = SLValue<bool>::create(
        "framewindow.show_timing", &SLSettings::get()->frameWindow.showTiming);
    // GucciBot: anticroom's precision readout and our L* HUD are the same
    // feature. anticroom's toggle drives ours, so there is one switch and one readout.
    SLValuePtr<bool> m_showPrecision = SLValue<bool>::create(
        "framewindow.show_precision",
        &SLSettings::get()->frameWindow.lstarHud);
    SLValuePtr<int> m_labelWindow = SLValue<int>::create(
        "framewindow.label_window",
        &SLSettings::get()->frameWindow.labelWindow);
    SLValuePtr<float> m_labelCbf = SLValue<float>::create(
        "framewindow.label_cbf", &SLSettings::get()->frameWindow.labelCbf);
    SLValuePtr<int> m_labelTestCount = SLValue<int>::create(
        "framewindow.label_test_count",
        &SLSettings::get()->frameWindow.labelTestCount);
    SLValuePtr<bool> m_labelReleases = SLValue<bool>::create(
        "framewindow.label_releases",
        &SLSettings::get()->frameWindow.labelReleases);
    SLValuePtr<bool> m_labelApply = SLValue<bool>::create(
        "framewindow.label_apply", &SLSettings::get()->frameWindow.labelApply);
    SLValuePtr<bool> m_labelTest = SLValue<bool>::create(
        "framewindow.label_test", &SLSettings::get()->frameWindow.labelTest);
    SLValuePtr<int64_t> m_cbfInputHz = SLValue<int64_t>::create(
        "framewindow.cbf_input_hz",
        &SLSettings::get()->frameWindow.cbfInputHz);
    SLValuePtr<bool> m_cbfWholeMarkers = SLValue<bool>::create(
        "framewindow.cbf_whole_markers",
        &SLSettings::get()->frameWindow.cbfWholeMarkers);
    SLValuePtr<int> m_cbfReadoutThreshold = SLValue<int>::create(
        "framewindow.cbf_readout_threshold",
        &SLSettings::get()->frameWindow.cbfReadoutThreshold);
    SLValuePtr<bool> m_cbfTickGround = SLValue<bool>::create(
        "framewindow.cbf_tick_ground",
        &SLSettings::get()->frameWindow.cbfTickGround);
    SLValuePtr<bool> m_entrySweep = SLValue<bool>::create(
        "framewindow.entry_sweep",
        &SLSettings::get()->frameWindow.entrySweep);
    SLValuePtr<bool> m_dependentSearch = SLValue<bool>::create(
        "framewindow.dependent_search",
        &SLSettings::get()->frameWindow.dependentSearch);
    SLValuePtr<bool> m_showSetupRange = SLValue<bool>::create(
        "framewindow.show_setup_range",
        &SLSettings::get()->frameWindow.showSetupRange);
    SLValuePtr<bool> m_showHzReadout = SLValue<bool>::create(
        "framewindow.show_hz_readout",
        &SLSettings::get()->frameWindow.showHzReadout);
    SLValuePtr<bool> m_setupHoldModes = SLValue<bool>::create(
        "framewindow.setup_hold_modes",
        &SLSettings::get()->frameWindow.setupHoldModes);
    SLValuePtr<bool> m_markSetupVarying = SLValue<bool>::create(
        "framewindow.mark_setup_varying",
        &SLSettings::get()->frameWindow.markSetupVarying);
    SLValuePtr<bool> m_subframeBisect = SLValue<bool>::create(
        "framewindow.subframe_bisect",
        &SLSettings::get()->frameWindow.subframeBisect);
    SLValuePtr<bool> m_jointSetupSweep = SLValue<bool>::create(
        "framewindow.joint_setup_sweep",
        &SLSettings::get()->frameWindow.jointSetupSweep);
    SLValuePtr<bool> m_setupAcrossReleases = SLValue<bool>::create(
        "framewindow.setup_across_releases",
        &SLSettings::get()->frameWindow.setupAcrossReleases);
    SLValuePtr<bool> m_subframeAll = SLValue<bool>::create(
        "framewindow.subframe_all", &SLSettings::get()->frameWindow.subframeAll);
    SLValuePtr<int> m_subframeScanPercent = SLValue<int>::create(
        "framewindow.subframe_scan_percent",
        &SLSettings::get()->frameWindow.subframeScanPercent);
    // GucciBot (2026-10-23): Faster sub-tick search (planSubtickSeed).
    SLValuePtr<bool> m_fastSubtick = SLValue<bool>::create(
        "framewindow.fast_subtick", &SLSettings::get()->frameWindow.fastSubtick);
    SLValuePtr<int> m_subframeDecimals = SLValue<int>::create(
        "framewindow.subframe_decimals",
        &SLSettings::get()->frameWindow.subframeDecimals);
    SLValuePtr<bool> m_showDesynced = SLValue<bool>::create(
        "framewindow.show_desynced", &SLSettings::get()->frameWindow.showDesynced);
    SLValuePtr<bool> m_showHud = SLValue<bool>::create(
        "framewindow.show_hud", &SLSettings::get()->frameWindow.showHud);
    SLValuePtr<bool> m_playSounds = SLValue<bool>::create(
        "framewindow.play_sounds",
        &SLSettings::get()->frameWindow.playSounds);
    SLValuePtr<float> m_soundVolume = SLValue<float>::create(
        "framewindow.sound_volume",
        &SLSettings::get()->frameWindow.soundVolume);
    SLValuePtr<float> m_markerRadius = SLValue<float>::create(
        "framewindow.marker_radius",
        &SLSettings::get()->frameWindow.markerRadius);
    SLValuePtr<float> m_markerScale = SLValue<float>::create(
        "framewindow.marker_scale", &SLSettings::get()->frameWindow.markerScale);

    SLValuePtr<bool> m_enabled = SLValue<bool>::create(
        "framewindow.enabled", &SLSettings::get()->frameWindow.enabled);
    SLValuePtr<int> m_algorithm = SLValue<int>::create(
        "framewindow.algorithm", &SLSettings::get()->frameWindow.algorithm);
    SLValuePtr<int> m_sweepRange = SLValue<int>::create(
        "framewindow.sweep_range", &SLSettings::get()->frameWindow.sweepRange);
    SLValuePtr<int> m_maxWindow = SLValue<int>::create(
        "framewindow.max_window", &SLSettings::get()->frameWindow.maxWindow);
    SLValuePtr<int> m_maxFrames = SLValue<int>::create(
        "framewindow.max_frames", &SLSettings::get()->frameWindow.maxFrames);
    SLValuePtr<int> m_slack = SLValue<int>::create(
        "framewindow.slack", &SLSettings::get()->frameWindow.slack);
    SLValuePtr<int> m_recoveryRange = SLValue<int>::create(
        "framewindow.recovery_range",
        &SLSettings::get()->frameWindow.recoveryRange);
    SLValuePtr<bool> m_subframeProbe = SLValue<bool>::create(
        "framewindow.subframe_probe",
        &SLSettings::get()->frameWindow.subframeProbe);
    SLValuePtr<int> m_tightThreshold = SLValue<int>::create(
        "framewindow.tight_threshold",
        &SLSettings::get()->frameWindow.tightThreshold);
    SLValuePtr<bool> m_analysisVisuals = SLValue<bool>::create(
        "framewindow.analysis_visuals",
        &SLSettings::get()->frameWindow.analysisVisuals);
    SLValuePtr<bool> m_lockCamera = SLValue<bool>::create(
        "framewindow.lock_camera", &SLSettings::get()->frameWindow.lockCamera);
    SLValuePtr<bool> m_hideSpawnEffects = SLValue<bool>::create(
        "framewindow.hide_spawn_effects",
        &SLSettings::get()->frameWindow.hideSpawnEffects);
    SLValuePtr<int> m_budgetMs = SLValue<int>::create(
        "framewindow.budget_ms", &SLSettings::get()->frameWindow.budgetMs);
    SLValuePtr<bool> m_turbo = SLValue<bool>::create(
        "framewindow.turbo", &SLSettings::get()->frameWindow.turbo);
    SLValuePtr<int> m_turboBudgetMs = SLValue<int>::create(
        "framewindow.turbo_budget_ms",
        &SLSettings::get()->frameWindow.turboBudgetMs);
    SLValuePtr<bool> m_adaptiveBudget = SLValue<bool>::create(
        "framewindow.adaptive_budget",
        &SLSettings::get()->frameWindow.adaptiveBudget);
    SLValuePtr<int> m_budgetSharePercent = SLValue<int>::create(
        "framewindow.budget_share_percent",
        &SLSettings::get()->frameWindow.budgetSharePercent);
    SLValuePtr<int> m_maxBudgetMs = SLValue<int>::create(
        "framewindow.max_budget_ms",
        &SLSettings::get()->frameWindow.maxBudgetMs);
    SLValuePtr<bool> m_fullRangeSweep = SLValue<bool>::create(
        "framewindow.full_range",
        &SLSettings::get()->frameWindow.fullRangeSweep);
    SLValuePtr<bool> m_checkPastNext = SLValue<bool>::create(
        "framewindow.check_past_next",
        &SLSettings::get()->frameWindow.checkPastNextInput);
    SLValuePtr<bool> m_twoPlayerFixes = SLValue<bool>::create(
        "framewindow.two_player_fixes",
        &SLSettings::get()->frameWindow.twoPlayerFixes);
    // GucciBot (2026-11-16): the two experimental sub-tick rules (shim.hpp),
    // taken once per run.
    SLValuePtr<bool> m_subtickOffTickEdgesV = SLValue<bool>::create(
        "framewindow.subtick_off_tick_edges",
        &SLSettings::get()->frameWindow.subtickOffTickEdges);
    SLValuePtr<bool> m_steerSubtickMergeV = SLValue<bool>::create(
        "framewindow.steer_subtick_merge",
        &SLSettings::get()->frameWindow.steerSubtickMerge);
    // GucciBot (2026-11-10): Ship Steering (taken once per run, startRange).
    SLValuePtr<bool> m_shipSteering = SLValue<bool>::create(
        "framewindow.ship_steering",
        &SLSettings::get()->frameWindow.shipSteering);
    SLValuePtr<int> m_steerReaction = SLValue<int>::create(
        "framewindow.steer_reaction",
        &SLSettings::get()->frameWindow.steerReactionMs);
    SLValuePtr<bool> m_testAllReleases = SLValue<bool>::create(
        "framewindow.all_releases",
        &SLSettings::get()->frameWindow.testAllReleases);
    SLValuePtr<bool> m_testShipReleases = SLValue<bool>::create(
        "framewindow.ship_releases",
        &SLSettings::get()->frameWindow.testShipReleases);
    SLValuePtr<bool> m_orbAwareReleaseSkip = SLValue<bool>::create(
        "framewindow.orb_release_skip",
        &SLSettings::get()->frameWindow.orbAwareReleaseSkip);
    // GucciBot (2026-12-22): Dash orb releases (release_rules.hpp).
    SLValuePtr<bool> m_testDashReleases = SLValue<bool>::create(
        "framewindow.dash_releases",
        &SLSettings::get()->frameWindow.testDashReleases);

   private:
    struct Sample {
        uint32_t frame = 0;
        cocos2d::CCPoint position{};
        bool player2 = false;
        bool release = false;
        bool orbDash = false;
        bool orbNonDash = false;
        bool endsDash = false;  // a release that ended a dash orb's dash (noteRelease)
        slc::ActionType type = slc::ActionType::Jump;
        size_t actionIndex = 0;
        char gamemode = 'C';
    };

    enum class Stage {
        Idle,
        Capture,
        ResolveSetup,
        Advance,
        Snapshot,
        Probe,
        Recover,
        Rewind,
        Dependent,
        Suggest,
        Middle,
        Finish,
    };

    enum class StepResult {
        Reached,
        Died,
        OutOfBudget,
    };

    enum class Phase { Nominal, Earlier, Later, Subframe };

    StepResult stepToward(PlayLayer* pl, uint32_t until);

    bool collectSamples();
    void foldSwiftClicks();
    void applyOrbAwareSkip();

    void beginClick();
    void beginShift(int64_t shift, ShiftMode mode = ShiftMode::Retime);
    bool bufferShiftValid(int64_t shift) const;
    int64_t nextBisectShift() const;
    bool startSubframeProbe();
    // GucciBot (2026-10-23): Faster sub-tick search (framewindow.cpp, before
    // startSubframeProbe).
    void clearSubtickSeed();
    void planSubtickSeed(bool coarseHoles);
    void seedSubtickSide(Phase side);
    void walkSubtickSide(Phase side);
    void launchSeedLeg(int64_t slot, bool outer);
    void advanceSeed(bool survived);
    std::string describeSubtickSearch() const;
    void concludeShift(bool survived);
    void advanceSweep(bool survived);
    void noteSweepStep(bool survived, bool counting);
    void beginRecovery();
    void finishClick();
    void abortClick(char const* why);
    void nextClick();
    void finish(std::string message, bool ok);

    bool restoreToBranch();
    void releaseCheckpoint();
    long negRoom(size_t idx) const;


    static constexpr size_t NO_INDEX = static_cast<size_t>(-1);
    size_t nextSampleFor(size_t idx) const;
    size_t prevSampleFor(size_t idx) const;
    size_t prevActionFor(size_t ai, bool player2) const;
    size_t nextActionFor(size_t ai, bool player2) const;
    size_t pairedReleaseFor(size_t ai, bool tickGroups = true) const;
    long posRoom(size_t idx) const;
    // GucciBot (2026-10-23): how far a test leg runs past an input it placed
    // at `from` (action `afterAi`). One rule; it was five copies. `pastNext`:
    // Check Past Next Input.
    int64_t legReach(size_t afterAi, int64_t from, size_t skip,
                     bool pastNext = false) const;

    double m_resultsTps = 240.0;
    int m_timingMark = -1;
    int m_timingShown = -1;

    int64_t m_coarseLow = 0;
    int64_t m_coarseHigh = 0;
    bool m_coarseNominalDied = false;
    int64_t m_coarseMaxNeg = 0;
    int64_t m_coarseMaxPos = 0;

    bool m_restoring = false;
    int m_lastKillerId = -1;
    cocos2d::CCPoint m_lastKillerPos{};

    static constexpr float TRAIL_TOLERANCE = 1.0f;
    bool m_trailChecked = false;
    bool m_trailDiverged = false;
    size_t m_trailCursor = 0;

    bool m_trackingPath = false;

    void splitSlots(int64_t slots, int& tickShift,
                    double& fraction) const;

    std::vector<bool> m_inSetupGroup;

    static bool isSetupMode(char gamemode);
    static bool isHoldMode(char gamemode);
    bool setupVarying(FrameWindowMark const& mk) const;
    FrameWindowTier const* tierForFrames(float frames) const;
    FrameWindowTier const* visibleTierFor(FrameWindowMark const& mk) const;
    // What the overlay draws with: Default Look's fixed bands when it's on
    // (default_look.hpp), else the player's. L* and Copy info don't use these.
    FrameWindowTier const* displayTierFor(FrameWindowMark const& mk) const;
    std::vector<FrameWindowTier> const& hudBands() const;
    std::string decorate(FrameWindowMark const& mk, std::string text) const;

    struct SetupGroup {
        size_t first;
        size_t count;
    };
    std::vector<SetupGroup> m_setupGroups;
    size_t m_setupGroupCursor = 0;

    // GucciBot (2026-12-20): how far each input after a group's first may move
    // earlier and later in its joint legs (beginSetupGroup); one symmetric
    // range until then.
    std::vector<int> m_setupFollowerEarlier;
    std::vector<int> m_setupFollowerLater;
    int m_setupLeaderShift = 0;
    std::vector<int> m_setupCombo;
    bool m_setupLegActive = false;
    uint32_t m_setupLegTarget = 0;

    std::vector<std::pair<int, std::vector<int>>> m_setupSurvivors;
    std::vector<std::pair<int, int>> m_setupRange;

    std::vector<std::pair<int, int>> m_sampleBand;
    bool m_entryActive = false;
    bool m_entryDone = false;
    int m_entryOffset = 0;
    std::vector<int> m_entryQueue;
    int m_entryMin = 0;
    int m_entryMax = 0;
    bool m_entryFailed = false;
    size_t m_entryPrevAi = 0;
    uint32_t m_entryBranch = 0;
    FrameWindowMark m_entryMark;

    FrameWindowMark buildMark() const;
    bool advanceEntryPass(FrameWindowMark const& mk);

    long long m_stepNanos = 0;
    long long m_stepCount = 0;
    long long m_fineLegs = 0;
    // GucciBot (2026-10-23): sub-tick legs, the nominal too, for the log: this
    // input's, and the run's for the [fw][finish] line.
    long long m_fineLegsClick = 0;
    long long m_fineLegsRun = 0;
    bool m_warnedResolution = false;
    long long m_restoreNanos = 0;
    long long m_restoreCount = 0;
    long long m_tickNanos = 0;

    std::chrono::steady_clock::time_point m_lastTickCall{};
    bool m_haveLastTickCall = false;

    std::vector<FrameWindowMark> m_results;
    std::vector<FrameWindowMessage> m_messages;
    std::vector<char> m_messageSpawned;
    void spawnMessages(PlayLayer* pl, uint32_t frame);
    std::vector<Sample> m_samples;
    std::vector<uint32_t> m_originalFrames;
    std::vector<double> m_originalOffsets;
    bool m_subtickMacro = false;

    int64_t placeSubtick(size_t k, int64_t slots, int64_t ticks);
    void restoreOffsets();

    bool m_running = false;
    std::string m_status;
    bool m_lastOk = false;
    std::string m_stage;

    Stage m_stageId = Stage::Idle;
    size_t m_index = 0;
    size_t m_total = 0;
    int m_measured = 0;
    int m_skipped = 0;
    int m_desynced = 0;
    int m_filtered = 0;
    bool m_desyncPending = false;

    int m_sweep = 6;
    int m_maxWin = 0;
    int m_horizon = 240;
    int m_slack_ = 3;
    int m_recovery = 4;
    Algorithm m_algo = Algorithm::TimeBased;
    bool m_pastNext = false;
    bool m_offTickEdges = false;  // GucciBot (2026-11-16): subtickOffTickEdges, this run's
    bool m_steerMerge = false;    // GucciBot (2026-11-16): steerSubtickMerge, this run's
    // GucciBot (2026-10-23): the 2-player fixes for this run, and whether its
    // level is a 2-player one; both taken when it starts.
    bool m_twoPlayer = false;
    bool m_twoPlayerLevel = false;
    // GucciBot (2026-12-22): the macro has events a test never moves, TPS
    // changes or changes of a player's hitbox (dispatchesByFrame). Taken when
    // the run starts.
    bool m_fixedEvents = false;
    // GucciBot (2026-12-22): this run's level has Time Warp triggers, so its
    // legs run one tick an update whatever the Tick batch setting says (why:
    // startRun). Taken when the run starts.
    bool m_timeWarpLevel = false;
    // The most ticks this run puts in one update.
    int stepBatch() const {
        return m_timeWarpLevel ? 1 : std::clamp(m_stepBatch->inner(), 1, 64);
    }

    // GucciBot (2026-10-23): the replay's dispatch order for the actions as
    // they stand now, its cursor after the current frame (dispatchesByFrame
    // only; nothing otherwise). `legStarts`: a test leg starts here, and
    // checkLegDispatch looks at it when it ends.
    void syncDispatch(bool legStarts = false);
    void checkLegDispatch();
    uint32_t m_dispatchLegFrom = 0;
    size_t m_dispatchLegStart = 0;
    // The leg's actions placed on or before the frame it starts from that
    // the macro has after it: the order counts them handed out, so they
    // never play.
    size_t m_dispatchLegBehind = 0;
    bool m_dispatchLegArmed = false;
    // GucciBot (2026-10-23): who a CBF split for the input under test is armed
    // for (cbf::Armed::player): its own player with splitsByPlayer, else -1.
    int cbfArmPlayer() const;
    // GucciBot (2026-11-09): who a sub-tick Retime leg's tail ticks are armed
    // for: the measured player in any 2-player level, else -1.
    int tailArmPlayer() const;
    // GucciBot (2026-10-23): whether a move that carries everything after a
    // point (the joint setup sweep, the entry offset) carries action k, for a
    // move of a `player2` input: with countsByPlayer only that player's own
    // inputs, else every action. And the entry offset action k gets.
    bool movesWith(size_t k, bool player2) const;
    int64_t entryShift(size_t k) const;
    // GucciBot (2026-10-23): the 2-player fixes in a 1-player level. For each
    // action, the same click stored again under the other player's flag on
    // the same tick (some imports write a dual's click for both players), or
    // NO_INDEX; empty unless the macro has such a pair (pairDualClicks).
    std::vector<size_t> m_partner;
    size_t partnerOf(size_t k) const {
        return k < m_partner.size() ? m_partner[k] : NO_INDEX;
    }
    void pairDualClicks();
    std::vector<size_t> dualPartners(size_t* pairsOut) const;
    void followPartner(size_t k);
    bool inRetimeTail(size_t k, size_t ai, bool player2) const;
    // GucciBot (2026-11-16): a tick with more than one press of one player
    // (spam and multiclick macros: press, release, press... on one tick) is
    // one click, led by its first press. For each action, that first press
    // when the action is one of the others on its tick (it gets no window of
    // its own and moves wherever the first press goes), else NO_INDEX; for a
    // first press, the last action of its tick's click. Both empty when the
    // macro has no such tick (groupTickPresses).
    std::vector<size_t> m_tickLead;
    std::vector<size_t> m_tickLast;
    size_t tickLeadOf(size_t k) const {
        return k < m_tickLead.size() ? m_tickLead[k] : NO_INDEX;
    }
    size_t tickLastOf(size_t k) const {
        return k < m_tickLast.size() && m_tickLast[k] != NO_INDEX ? m_tickLast[k] : k;
    }
    bool inTickOf(size_t k, size_t lead) const {
        return lead != NO_INDEX && this->tickLeadOf(k) == lead;
    }
    // GucciBot (2026-11-16): that, or the other half (pairDualClicks) of one
    // of those actions, which moves with it (followPartner).
    bool inClickTick(size_t k, size_t lead) const {
        return this->inTickOf(k, lead) || this->inTickOf(this->partnerOf(k), lead);
    }
    void groupTickPresses();

    uint32_t m_recorded = 0;
    int64_t m_maxNeg = 0;
    int64_t m_maxPos = 0;
    bool m_clamped = false;
    uint32_t m_branchFrame = 0;

    Phase m_phase = Phase::Nominal;
    int64_t m_shift = 0;
    int64_t m_releaseFrame = -1;
    std::vector<int64_t> m_tailArm;
    static constexpr size_t MAX_DEAD_TRACKED = 256;
    std::vector<int64_t> m_deadShifts;

    int64_t m_low = 0;
    int64_t m_high = 0;
    int64_t m_validCount = 0;
    // GucciBot (2026-10-23): this click's count stopped at Max Window.
    bool m_hitMaxWindow = false;
    bool m_bisect = false;
    bool m_scanning = false;
    int64_t m_scanStep = 1;
    int64_t m_islandSeed = 0;
    int64_t m_scanLastDead = 0;
    bool m_gallopping = false;
    int64_t m_gallopStep = 1;
    int64_t m_bisectLo = 0;
    int64_t m_bisectHi = 0;

    // GucciBot (2026-10-23): Faster sub-tick search. How a side of a sub-tick
    // pass is searched: Off (no seeded plan, both sides searched the usual
    // way), None (no room that side), Walk (the usual way: no bracket from
    // the whole-frame edge), Seeded (from it), Fallback (a check disagreed
    // with the whole-frame count, then the usual way).
    enum class SeedMode : uint8_t { Off, None, Walk, Seeded, Fallback };
    bool m_fastSub = false;        // the switch, as this run started
    bool m_seedPlan = false;       // this sub-tick pass seeds the sides it can
    bool m_seedStarted = false;    // ...and got as far as starting one
    bool m_seedLeg = false;        // the leg running is one of the seed's checks
    bool m_seedOuterStep = false;  // ...of the tick past the edge, not a tick up to it
    bool m_fineNominalSkipped = false;
    int64_t m_seedInner = 0;       // this side's bracket, in slots: the edge tick...
    int64_t m_seedOuter = 0;       // ...and the tick past it
    SeedMode m_seedEarly = SeedMode::Off;
    SeedMode m_seedLate = SeedMode::Off;
    char const* m_seedWhy = "";    // why a click or a side isn't seeded, for the log
    char const* m_seedEarlyWhy = "";
    char const* m_seedLateWhy = "";

    bool m_negCounting = true;
    bool m_posCounting = true;
    bool m_nominalDied = false;
    int64_t m_deadRun = 0;
    bool m_splitWindow = false;
    int64_t m_splitShift = 0;

    uint32_t m_legPressFrame = UINT32_MAX;
    bool m_legPressBuffered = false;
    bool m_legPressSeen = false;
    bool m_fineCrossedNeighbour = false;
    bool m_legPressOnGround = false;
    double m_legPressYVel = 0.0;
    std::map<uint32_t, bool> m_tickBuffered;

    bool m_testActive = false;
    uint32_t m_testTarget = 0;
    // GucciBot (2026-10-23): where this click's nominal leg ends.
    uint32_t m_nominalTarget = 0;
    bool m_restoreFailed = false;
    bool m_probeDied = false;

    bool m_recoveryActive = false;
    int m_recoveryOffset = 0;

    bool m_savedCanDie = false;
    bool m_savedExpectsDeath = false;
    bool m_wasPaused = false;
    bool m_mutedAudio = false;

    void muteAudio();
    void unmuteAudio();

    CheckpointObject* m_cpObject = nullptr;
    SavedCheckpoint m_saved;
    bool m_haveCheckpoint = false;

    std::vector<tbuf::Sample> m_trailP1;
    std::vector<tbuf::Sample> m_trailP2;

    uint32_t m_captureHeartbeat = 0;
    // GucciBot (2026-12-22): the capture tick's first jump release, by button
    // side: 0 none, 1 it ended no dash, 2 it ended one (noteRelease).
    std::array<uint8_t, 2> m_tickRelease{};
    uint32_t m_legCounter = 0;

    uint32_t m_generation = 0;

    void updateDisplay(PlayLayer* pl);
    std::chrono::steady_clock::time_point m_runStart{};
    // GucciBot (2026-11-18): when the probe stage's first input was done
    // (probeTimeLeft; none yet: the epoch).
    std::chrono::steady_clock::time_point m_probeFirstDoneAt{};
    void updateTiming(PlayLayer* pl, FrameWindowMark const* mk);
    void refreshTiming(PlayLayer* pl);

    static bool setupChainable(Sample const& s);
    void detectSetupGroups();
    void deriveSetupRanges(SetupGroup const& sg);
    void beginSetupGroup(SetupGroup const& sg);
    void beginSetupLeg(SetupGroup const& sg);
    bool advanceSetupCombo(SetupGroup const& sg);
    void endSetupGroup(SetupGroup const& sg);
    void applySetupFrames(SetupGroup const& sg, int leaderShift,
                          std::vector<int> const& combo);
    std::string formatSubframe(float frames) const;
    // GucciBot (2026-10-29): `redraw` puts back a marker the player passed
    // before the display was rebuilt: no pulse, no slide in from the player.
    void spawnMarker(PlayLayer* pl, FrameWindowMark const& mk,
                     FrameWindowTier const* tier, bool redraw = false);
    void redrawPassed(PlayLayer* pl, uint32_t frame);
    std::optional<cocos2d::CCPoint> dualTwin(PlayLayer* pl,
                                             FrameWindowMark const& mk,
                                             char const** from = nullptr) const;
    void rebuildHud(PlayLayer* pl);
    void updateLStarHud(PlayLayer* pl);
    // Frames of the inputs handed to the L* solver, in the order it sorted
    // them, so m_lstarFrames[i] pairs with result().m_perInput[i]. Needed to
    // show the RUNNING value at the frame the player has reached.
    std::vector<uint32_t> m_lstarFrames;
    void refreshHudCounts(PlayLayer* pl);
    void updateHudFlash(PlayLayer* pl, uint32_t frame, double tps);
    void updatePrecisionReadout(PlayLayer* pl, uint32_t frame);

    uint32_t m_precisionGeneration = UINT32_MAX;

    bool m_partial = false;
    uint32_t m_probeFrom = 0;
    uint32_t m_probeTo = UINT32_MAX;
    std::vector<FrameWindowMark> m_keptResults;
    // GucciBot: hand-typed windows from before a run, put back over its
    // results when it finishes.
    std::vector<FrameWindowMark> m_manualKept;
    void reapplyManual();
    std::vector<FrameWindowMessage> m_keptMessages;
    // GucciBot (2026-10-29): a run keeps the text messages aside, a whole run
    // too, with the inputs each one starts and ends on, and finish() stands
    // them back on those inputs wherever the run left them in the results.
    struct InputKey {
        uint32_t frame = 0;
        bool player2 = false;
        bool release = false;
    };
    struct MessageAnchor {
        bool valid = false;
        InputKey first, last;
    };
    std::vector<MessageAnchor> m_keptMessageAnchors;
    std::vector<MessageAnchor> anchorMessages() const;
    void putBackMessages();
    void reanchorMessages(std::vector<MessageAnchor> const& anchors);
    int resultIndexFor(InputKey const& key) const;

    bool inProbeRange(size_t index) const;
    void mergeKept();

    // GucciBot (2026-11-15): the three steps finish() takes to put a run's
    // results together, on any list of them, so a running run's windows file
    // (runSnapshot) is put together the same way. `old` stays where `results`
    // has no window for its input; typed windows go back over the results;
    // the messages go back on the inputs they stood on.
    static void mergeOld(std::vector<FrameWindowMark>& results,
                         std::vector<FrameWindowMark> const& old);
    static bool applyManual(std::vector<FrameWindowMark>& results,
                            std::vector<FrameWindowMark> const& manual);
    static int resultIndexIn(std::vector<FrameWindowMark> const& results,
                             InputKey const& key);
    static void reanchorIn(std::vector<FrameWindowMessage>& messages,
                           std::vector<FrameWindowMark> const& results,
                           std::vector<MessageAnchor> const& anchors);
    // GucciBot (2026-11-15): Calculate never loses a long run. A whole run
    // (and a Continue counting again an older run's windows) keeps the old
    // windows it is counting again aside here (typed ones are m_manualKept's),
    // so a run that stops keeps those of the inputs it hadn't reached.
    std::vector<FrameWindowMark> m_recountOld;
    uint32_t m_recountFrom = UINT32_MAX;  // see recountFrom()
    bool m_olderP2Count = false;          // see olderP2Count()
    bool m_gdIgnoreDamage = false;        // see gdIgnoreDamage()
    bool m_gdIgnoreDamageSeen = false;    // Ignore Damage seen by the running run
    // The level the running run started in (GucciBot, 2026-11-22): a run
    // stopped by leaving the level writes its results after the level is
    // gone, and its .fwac had no level name.
    std::string m_runLevelName;
    // This run counts every input again from some point on: a whole run, or
    // a Continue past a recountFrom mark (m_recountOld is its old windows).
    bool m_recounting = false;
    // Stopped before the end (Cancel, leaving the level, the time cap, a
    // replay that can't go on), at m_stopAt: the first input it hadn't done.
    bool m_stoppedShort = false;
    uint32_t m_stopAt = UINT32_MAX;
    // The first input a running run hasn't counted yet (0 in the capture
    // pass, UINT32_MAX once every input is probed).
    uint32_t stopFrame() const;
    void stopShort() {
        m_stoppedShort = true;
        m_stopAt = this->stopFrame();
    }
    // The recountFrom a run leaves, stopped at `stopAt` with old windows from
    // there on kept (`carried`) or not.
    uint32_t recountAfter(bool carried, uint32_t stopAt) const;
    // What the run would leave if it stopped now.
    // GucciBot (2026-11-18): of the older windows `old`, those `fresh` doesn't
    // replace: how many were measured, and how many were desynced (counted as
    // skipped, as a run counts them). A window typed by hand for an input
    // that was never measured is neither.
    // (2026-11-18 review) Nor one this run tried and counted as skipped
    // (`tried`, resumeKey keys): an input counts once.
    static void keptCounts(std::vector<FrameWindowMark> const& fresh,
                           std::vector<FrameWindowMark> const& old,
                           std::vector<uint64_t> const& tried, int& measured,
                           int& skipped);
    // GucciBot (2026-11-18): the inputs this run counted as skipped (abortClick,
    // and the stop at an input it couldn't reach), as resumeKey keys, so an
    // older window kept for one isn't counted as measured too (keptCounts).
    std::vector<uint64_t> m_skippedKeys;
    void noteSkipped();
    void runSnapshot(std::vector<FrameWindowMark>& marks,
                     std::vector<FrameWindowMessage>& messages,
                     uint32_t& recountFrom, int* keptMeasured = nullptr,
                     int* keptSkipped = nullptr) const;
    bool writeResults(std::filesystem::path const& path,
                      std::vector<FrameWindowMark> const& marks,
                      std::vector<FrameWindowMessage> const& messages,
                      uint32_t recountFrom, int measured, int skipped,
                      int desynced) const;

    // GucciBot (2026-11-15): Continue from where it stopped (startResume).
    // The run behind both start() and startRange(); `resume` also skips
    // every input that has a window already.
    Report startRun(PlayLayer* pl, uint32_t from, uint32_t to, bool resume);
    // The inputs that had a window as the run started, sorted. A window
    // counts only under its own input's flag (the other half of a pair is no
    // input of its own: pairDualClicks).
    bool m_resume = false;
    int m_resumeNumber = 0;
    std::vector<uint64_t> m_resumeKeys;  // packed (framewindow.cpp, resumeKey)
    bool resumeCounted(uint32_t frame, bool player2, bool release) const;
    // Which samples a resumed run measures, by sample index, built once the
    // capture has settled the samples (buildResumeMask); empty until then.
    std::vector<char> m_probeMask;
    void buildResumeMask();
    // The desynced count from before a resumed run, added back when it
    // finishes. (GucciBot, 2026-11-18: its measured and skipped come from the
    // windows it keeps, keptCounts, not from the count before it: that count
    // held the windows past where the run before it stopped, which it counts
    // again, so a Continue counted them twice.)
    int m_resumePrevDesynced = 0;
    // How many inputs this run measures (all of them for a whole run).
    size_t probeTotal() const;
    // Where the probing started, for the overlay's time to go.
    size_t m_probeStartIndex = 0;
    bool m_lastKeptOthers = false;
    ResumePoint computeResumePoint(PlayLayer* pl) const;
    mutable ResumePoint m_resumeCache;
    mutable uint64_t m_resumeCacheKey = 0;
    mutable bool m_haveResumeCache = false;
    // Set by Cancel and by leaving the level, the two stops that aren't the
    // run going wrong: a range or Continue run stopped that way still saves.
    bool m_stoppedByPlayer = false;

    // The Suggest pass places its alignments and scans with these too, so
    // they stay as they are.
    static constexpr int DEP_POINTS = 7;
    static constexpr int DEP_SCAN_PER_TICK = 8;
    // GucciBot (2026-10-23): the dependent pass, reworked (framewindow.cpp,
    // above beginDependentPass). How many timings of the input an alignment
    // may scan looking for one that survives, once every guess at where it
    // went has died. A timing is one test run for a sub-tick input; for a
    // whole-frame one that dies, also its Buffer try, and with Recovery
    // Range its recovery legs (up to twice the recovery window more).
    static constexpr int DEP_SEARCH_LEGS = 24;

    // A tight input (b) and the input before it of the same player (a).
    // Shifts of b are counted in its own units: whole frames, or CBF slots
    // when Calculate counted its window sub-tick (res); a's alignments are in
    // frames.
    struct DependentPair {
        size_t a = 0;
        size_t b = 0;
        size_t markB = 0;
        double aLo = 0.0;
        double aHi = 0.0;
        // GucciBot (2026-10-23): the pair's checkpoint, a frame before the
        // earliest the input before goes. The pairs run in this order.
        uint32_t base = 0;
        int64_t resA = 1;
        int64_t resB = 1;
        // b's own window, Calculate's count, in b's units.
        int64_t strictLo = 0;
        int64_t strictHi = 0;
    };
    struct DependentTest {
        int64_t shift = 0;
        bool survived = false;
    };
    // b's window at one alignment of a.
    struct DependentPoint {
        double at = 0.0;
        bool survived = false;
        bool noRoom = false;
        int64_t lo = 0;
        int64_t hi = 0;
        bool clippedLo = false;
        bool clippedHi = false;
        int legs = 0;
    };
    enum class DepProbe : uint8_t { Find, Low, High };

    std::vector<DependentPair> m_depPairs;
    size_t m_depCursor = 0;
    int64_t m_depRes = 1;
    bool m_depBaseReady = false;
    bool m_depAdvancing = false;
    bool m_depLegActive = false;
    uint32_t m_depLegTarget = 0;
    int64_t m_depLegShift = 0;
    ShiftMode m_depLegMode = ShiftMode::Buffer;
    std::vector<double> m_depPoints;
    size_t m_depPoint = 0;
    std::vector<DependentPoint> m_depDone;
    // The alignment under test: every shift of b tried there, the room b has
    // (m_depLo..m_depHi; a Buffer leg only m_depBufLo..m_depBufHi), the
    // guesses still to try (shift, group), and b's window's edges as they're
    // found.
    std::vector<DependentTest> m_depTested;
    std::vector<std::pair<int64_t, int>> m_depQueue;
    size_t m_depQueueAt = 0;
    int m_depQueueGroup = -1;
    int64_t m_depLo = 0;
    int64_t m_depHi = 0;
    int64_t m_depBufLo = 0;
    int64_t m_depBufHi = 0;
    bool m_depFound = false;
    // The timing its window is the run around (the one nearest its own that
    // survived), once the guesses are done.
    bool m_depAnchored = false;
    int64_t m_depSurvivor = 0;
    DepProbe m_depProbe = DepProbe::Find;
    int64_t m_depLowStep = 1;
    int64_t m_depHighStep = 1;
    bool m_depLowDone = false;
    bool m_depHighDone = false;
    int64_t m_depLowEdge = 0;
    int64_t m_depHighEdge = 0;
    bool m_depLowClipped = false;
    bool m_depHighClipped = false;
    bool m_depRetry = false;
    // GucciBot (2026-10-23): with Recovery Range, the offset the input after
    // it moves in the retry to run next (0: its Buffer try), and in the leg
    // just run (0: not a recovery leg).
    int m_depRetryRecovery = 0;
    int m_depLegRecovery = 0;
    int m_depPointLegs = 0;
    int m_depPairLegs = 0;
    // The pass as a whole, for its summary line.
    long long m_depLegs = 0;
    int m_depIndependent = 0;
    int m_depFlagged = 0;
    int m_depSkipped = 0;
    std::chrono::steady_clock::time_point m_depPassStart{};
    std::chrono::steady_clock::time_point m_depPairStart{};
    std::string m_depFinishMessage;

    bool beginDependentPass(std::string message);
    bool stepDependent(PlayLayer* pl);
    void startDependentPoint();
    bool nextDependentShift(int64_t& shift, ShiftMode& mode, int& recovery);
    void launchDependentLeg(int64_t shift, ShiftMode mode, int recovery);
    void recordDependentLeg(bool survived);
    void finishDependentPoint();
    void finishDependentPair();
    double depPlaced(size_t k) const;
    bool depBufferValid(int64_t shift) const;
    int nextDepRecovery(int64_t shift, int from) const;
    void resetActions();
    void placeAt(size_t k, double pos);
    size_t resultFor(size_t sample) const;

    // ---- GucciBot: Juice's Alignment-Independent method, as Calculate's
    // suggestion for suspicious clicks (framewindow.cpp, beginSuggestPass).
    struct SuggestClick {
        size_t a = 0;      // the sample before it (NO_INDEX: none)
        size_t b = 0;      // the suspicious click's sample
        size_t markB = 0;  // its result
        std::vector<double> alignments;  // where the one before goes, in frames from its own
        int64_t res = 1;    // the click's shifts per frame: CBF slots for a sub-tick click
        double strict = 0;  // Calculate's own count for it, in frames
        // GucciBot (2026-12-29): the alignment (the last one, a 0) with the one
        // before where the macro has it and only the input after it free, for a
        // click Juice's way has no answer for. NO_INDEX: not measured.
        size_t own = static_cast<size_t>(-1);
        uint32_t base = 0;  // the frame its tests start from
    };

    std::vector<SuggestClick> m_sugClicks;
    size_t m_sugCursor = 0;
    size_t m_sugAlign = 0;
    bool m_sugBaseReady = false;
    bool m_sugAdvancing = false;
    bool m_sugLegActive = false;
    uint32_t m_sugLegTarget = 0;
    std::vector<int64_t> m_sugScan;   // the click's shifts at this alignment (in res units)
    // Per shift: -1 not tried (nor needed yet), 0 dead, 1 survived and the
    // next input could follow. The scan is lazy (nextSuggestShift).
    std::vector<signed char> m_sugViable;
    std::vector<size_t> m_sugOrder;   // the scan's shifts, the click's own timing's nearest first
    size_t m_sugOrderAt = 0;
    size_t m_sugTesting = NO_INDEX;   // the scan shift under test; NO_INDEX for a bisection step
    size_t m_sugBest = NO_INDEX;      // the viable shift nearest the click's own timing
    size_t m_sugLeft = 0, m_sugRight = 0;  // the viable run around it, as far as found
    int64_t m_sugShift = 0;           // the shift under test
    bool m_sugEdgesSet = false;       // the run is found; its edges are being bisected
    bool m_sugFound = false;
    int64_t m_sugLow = 0, m_sugLowDead = 0, m_sugAlive = 0, m_sugDead = 0;
    bool m_sugInCont = false;         // testing the input after it for this shift
    size_t m_sugContAction = 0;       // that input's action index, or NO_INDEX
    std::vector<int64_t> m_sugContScan;
    size_t m_sugContAt = 0;
    std::vector<double> m_sugWidths;   // the click's window at each alignment, in frames
    std::string m_sugFinishMessage;

    bool beginSuggestPass(std::string message);
    int64_t suggestReach() const;
    int64_t suggestOwnReach() const;
    bool pinnedFromBehind(size_t sample) const;
    bool stepSuggest(PlayLayer* pl);
    void startSuggestAlignment();
    bool nextSuggestShift(int64_t& shift);
    void recordSuggestTest(bool viable);
    void buildSuggestContinuation(int64_t clickShift);
    void launchSuggestLeg();
    void recordSuggestLeg(bool survived);
    void finishSuggestClick();

    // ---- GucciBot (2026-12-27): the middle path (framewindow.cpp, before
    // startMiddle; what it decides without the game is in middle_scan.hpp).
    struct MiddleSpot;  // the game just before an input (framewindow.cpp)
    // The path as far as it's found. All per sample but the last two.
    struct MiddleWay {
        std::vector<int64_t> place;               // how far it's moved
        std::vector<char> held;                   // stays at its own timing
        std::vector<std::vector<int64_t>> tries;  // its timings that work, best first
        std::vector<size_t> tryAt;
        std::vector<std::pair<int64_t, int64_t>> run;  // its window from there
        std::vector<double> chance;                    // how often it's hit where it is
        std::vector<std::shared_ptr<MiddleSpot>> spots;  // before the last few inputs
        gucci::middle::Scan own;  // the timings of the one being placed
    };
    struct Middle : MiddleWay {
        enum class Step {
            Go,     // to a tick before the earliest the input can go
            Own,    // which of its timings work
            Next,   // whether the input after it still works from there
            Check,  // the whole macro once more, from the start
        };
        bool on = false;
        std::vector<uint32_t> original;  // the macro's own frames
        std::vector<char> counted;       // per action: an input measured on its own
        // Per sample, from the macro's own count (-1: not known): how often it's
        // hit aimed at its window's middle, and where the macro has it.
        std::vector<double> ownBest, ownAt;
        std::vector<FrameWindowMark> marks;
        size_t at = 0;       // the one being placed
        size_t end = 0;      // the ones from here on stay (the macro itself dies there)
        size_t stuck = 0;    // the furthest one that had no way on
        size_t back = 0;     // how many before it went back to their own timing
        int steps = 0;       // how many other timings were tried to get past it
        int checks = 0;
        Step step = Step::Go;
        bool going = false;
        bool again = false;  // Go goes back to an input for its next timing
        bool leg = false;    // a test is running
        bool alone = false;  // it moves this input only, not the ones after it
        int64_t shift = 0;   // what it tests
        uint32_t target = 0;
        gucci::middle::Scan after;
        gucci::middle::Choice pick;  // which of its timings that work it gets
        int64_t from = 0;            // the one the next input is looked at from
        double spread = 2.4;         // how far off clicks are, in ticks
        gucci::middle::Scan known;   // what's known about the next input from there
        size_t knownFor = static_cast<size_t>(-1);
        // The macro's own clicks over a stretch, where the path is worse
        // (middleOwn).
        struct Trial {
            bool on = false, good = false;
            size_t at = 0, back = 0;
            double worth = 0.0;
            MiddleWay first, best;
        } trial;
        size_t tried = static_cast<size_t>(-1);  // the input it was last looked at for
    };
    Middle m_mid;
    std::vector<uint32_t> m_midLine;  // the finished one's frames, for takeMiddle
    bool m_midEnded = false;

    void beginMiddle();
    bool stepMiddle(PlayLayer* pl);
    size_t middleRelease(size_t sample) const;
    void placeMiddle(size_t sample, int64_t shift);
    bool middleApart(size_t j, size_t k) const;
    bool middleAlone();
    void middleBounds(size_t sample, int64_t& from, int64_t& to) const;
    void middleLine();
    void middleLeg();
    void middleAfter(int64_t place);
    void middleStay(int64_t shift);
    void middleBack(bool otherTimings = true);
    void middleRewind(size_t to);
    bool middleOwn(bool found);
    void finishMiddle(bool plays);

    static constexpr int TRIP_BUDGET_MS = 100;
    static constexpr uint32_t TRIP_STALL_STEPS = 2000;
    static constexpr double TRIP_NOTE_SECONDS = 3.0;

    struct Trip {
        bool pending = false;
        bool active = false;
        uint32_t frame = 0;
        std::vector<uint32_t> checkpoints;
        size_t placed = 0;
        size_t expected = 0;
        bool record = false;
        bool paused = false;
        bool backstep = false;
        bool died = false;
        uint32_t stalled = 0;
        std::vector<tbuf::Sample> trail[2];
    };

    Trip m_trip;
    std::string m_tripTitle;
    std::string m_tripDetail;
    bool m_tripOk = true;
    std::chrono::steady_clock::time_point m_tripNoteAt{};

    void beginTrip();
    void stepTrip(PlayLayer* pl);
    void endTrip(PlayLayer* pl, bool arrived, std::string title,
                 std::string detail);
    void updateTripLabel(PlayLayer* pl);

    // ---- GucciBot (2026-10-23): the Leg Trail (framewindow.cpp, before
    // render()). The input under test's legs, newest last.
    enum class LegEnd : uint8_t { Running, Passed, Died };
    struct TrailLeg {
        // [0]: the player whose input is tested. [1]: player 2 through a
        // dual in a 1-player level, where the click moves both. A point with
        // x at LEG_BREAK breaks a line (a dual ended, or [0] changed player).
        std::vector<cocos2d::CCPoint> line[2];
        cocos2d::CCPoint deathAt{};
        LegEnd end = LegEnd::Running;
        bool died = false;     // deathAt is in; what a batch steps past it isn't the leg's
        bool player2 = false;  // a player-2 input in a 2-player level
        bool twin = false;     // a 1-player level: player 2 is drawn through duals
        bool onP2 = false;     // line[0] is following player 2 now
    };
    static constexpr size_t LEG_TRAIL_KEEP = 30;
    static constexpr size_t LEG_TRAIL_POINTS = 8000;  // across the kept legs
    std::vector<TrailLeg> m_trailLegs;
    size_t m_trailSample = NO_INDEX;
    bool m_legOpen = false;
    bool m_trailShown = false;
    // GucciBot (2026-11-18): the two draw nodes, held (retained) rather than
    // found by ID each frame. GD moves children out of a shader level's object
    // layer (KOCMOC: the trail's nodes ended up in another layer a frame
    // later), so the ID search missed them and made a new pair every frame;
    // the old ones stayed in the level after the run (test pass S6).
    cocos2d::CCDrawNode* m_legCaptureNode = nullptr;
    cocos2d::CCDrawNode* m_legTrailNode = nullptr;
    uint32_t m_trailVersion = 0;
    uint32_t m_trailDrawn = UINT32_MAX;
    // The capture's line drawn: frames [from, to) of m_capturePath.
    size_t m_trailCaptureFrom = 0;
    size_t m_trailCaptureTo = 0;

    void openTrailLeg();
    void closeTrailLeg(bool survived);
    void recordLegTick(GJBaseGameLayer* pl);
    void noteTrailDeath(PlayerObject* p);
    void dropLegTrail();

    static constexpr double HUD_FLASH_SECONDS = 0.53;

    int m_hudFlashTier = -1;
    uint32_t m_hudFlashFrame = 0;
    bool m_hudFlashActive = false;
    void cullOffscreen(PlayLayer* pl);
    void recountUpTo(uint32_t frame);

    uint32_t m_lastFrame = 0;
    bool m_haveLastFrame = false;
    int m_lastSpawn1P = -1;
    int m_lastSpawn2P = -1;
    std::map<int, int> m_hudCounts;
    uint32_t m_hudBuiltGeneration = UINT32_MAX;
    size_t m_hudBuiltTiers = 0;
};

#endif  // ANALYSIS_FRAMEWINDOW_HPP
