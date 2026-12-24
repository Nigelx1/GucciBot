#pragma once

// Compatibility seam for anticroom's frame-window analyzer.
//
// The analyzer arrived as Silicate source and is kept here as close to
// verbatim as it can be, so that when anticroom ships a fix we can drop the
// new file in and re-apply rather than re-port. Everything it reaches for on
// the Silicate side is defined below in GucciBot's terms: Bot::get() becomes
// GucciEngine, SLValue becomes a pointer to a field of our own settings
// struct, and slc::Action is gb::Action (same fields -- the analyzer was
// ported out of GucciBot in the first place, which is why 14 of the 17
// symbols it wants already matched by name).
//
// Keep this file as the ONLY place that knows about both naming worlds. If
// something here starts needing real logic rather than a rename, that's a
// sign it belongs in the engine instead.

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/GucciBot.hpp"
#include "core/action_types.hpp"
#include "core/checkpoint_player.hpp"
#include "analysis/ac/shapes.hpp"
#include "absense/compat/settings_types.hpp"

// Absense's pathfinder stack (src/absense/), reached through Bot below.
class TrajectoryManager;
class AbsensePathfinder;
class AbsAutoclicker;

// --- Silicate's action type is ours under a different name ------------------

namespace slc {
    using Action = gucci::gb::Action;
    using ActionType = gucci::gb::ActionType;
}

using gucci::SavedPlayerCheckpoint;

// anticroom's SavedCheckpoint and our SavedCheckpointState are the same idea with the
// same two player halves; only the frame field is spelled differently
// (m_frame vs m_frameOffset), which is renamed at the call sites.
using SavedCheckpoint = gucci::SavedCheckpointState;

class FrameWindowAnalyzer;

// --- sub-tick input offsets (anticroom's SCBF) -------------------------------

// SCBF macros carry a sub-tick offset per input -- where inside the frame it
// landed -- bit-cast into slc::Action::m_seed. gb::Action has a real field for
// it, m_subtick (2026-09-27), saved in GBR6's sub-tick section. These are anticroom's
// helpers over that field, same contract: only player inputs carry one, and
// anything outside (0, 1) reads as the tick edge.
namespace scbf {
    inline double offsetOf(slc::Action const& a) {
        if (!a.isInput()) return 0.0;
        return a.m_subtick > 0.0 && a.m_subtick < 1.0 ? a.m_subtick : 0.0;
    }
    inline void setOffset(slc::Action& a, double offset) {
        a.m_subtick = offset > 0.0 && offset < 1.0 ? offset : 0.0;
    }
    inline size_t offsetCount(std::vector<slc::Action> const& actions) {
        size_t n = 0;
        for (auto const& a : actions)
            if (offsetOf(a) > 0.0) n++;
        return n;
    }
    inline bool hasOffsets(std::vector<slc::Action> const& actions) {
        for (auto const& a : actions)
            if (offsetOf(a) > 0.0) return true;
        return false;
    }
}

// --- trail buffer -----------------------------------------------------------

// Silicate records each player's hitbox per frame (plus collisions, spider
// dashes and kills) in a trail buffer. It was stubbed here until 2026-09-26,
// which cost the analyzer three things: saving and restoring the trail around
// a run, checkCaptureAgainstTrail() -- a desync check against the recorded
// path, which self-disabled on the empty stream -- and dual-mode marker twins.
// All three are live again now that the real buffer is in.
// Silicate's trail buffer is ported for real now (src/trailbuf/). The analyzer
// only needs its Sample type here; the TrailBuffer itself is reached through
// Bot::trailBuffer(), defined in shim.cpp to keep this header free of a cycle
// (trailbuf.hpp includes this file for SLValue).
#include "trailbuf/generator.hpp"
class TrailBuffer;

// --- settings ---------------------------------------------------------------

struct FrameWindowTier {
    int id = 1;
    // GucciBot (2026-10-23): the edges can be decimals, like 0.3-0.5 for
    // sub-tick (CBF) windows (anticroom's antics-counter beta.5 changelog). A
    // band with two whole edges holds whole windows as it always did; see
    // analysis/ac/band_pick.hpp.
    float minWindow = 0.f;
    // GucciBot's bands top out at 10 -- past that a window is lenient enough
    // that the exact number stops mattering. anticroom's default is 999.
    float maxWindow = 10.f;
    std::string text = "";
    std::string audioPath = "";
    std::array<float, 4> color = {1.f, 1.f, 1.f, 1.f};
    bool showInHud = true;

    // Juice's marker shapes, per band -- circles, stars, spirals, polygons,
    // each Inverted (two concentric outlines) or Normal (filled donut).
    gbshape::Style style{gbshape::Shape::Circle, gbshape::Fill::Single};

    // A picture drawn in place of the shape, sized to the marker. Relative
    // paths look in the mod's config folder, then its resources, as the
    // sound does. Empty draws the shape. (The site's "give a tier its own
    // image"; rebuilt 2026-10-20.)
    std::string imagePath = "";

    // A pulse when the marker appears: the marker, its label or both grow to
    // pulseScale over pulseIn seconds, hold for pulseHold, and settle back
    // over pulseOut -- the fade-in, hold and fade-out the site promises.
    bool pulseMarker = false;
    bool pulseText = false;
    float pulseScale = 1.4f;
    float pulseIn = 0.08f;
    float pulseHold = 0.12f;
    float pulseOut = 0.25f;
    // GucciBot (2026-11-16): a color for the pulse. While it pulses, what
    // pulses (the marker, the label or both) turns this color and back, on
    // the same fade-in, hold and fade-out. Off, the pulse keeps the band's
    // own color, as it always did. The band's opacity is kept either way.
    bool pulseTint = false;
    std::array<float, 3> pulseColor = {1.f, 1.f, 1.f};
    // GucciBot (2026-11-16): a legend group. Shown bands with the same group
    // share one legend row (in the level and on Share my windows' picture),
    // named for the group, in the first one's color, with their counts added
    // up. Empty: the band has a row of its own, as always.
    std::string group = "";
};

// Copied field-for-field from anticroom's settings.hpp. Defaults are anticroom's too --
// with one deliberate exception noted at subframeProbe.
struct FrameWindowSettings {
    bool enabled = true;
    int algorithm = 0;
    int sweepRange = 14;
    // GucciBot (2026-10-23): Max Window, from anticroom's antics-counter beta.6
    // changelog: a whole-frame count that reaches this many frames stops there,
    // the input is marked wide (N+) and the run moves on. 0: off, today's count.
    int maxWindow = 0;
    int maxFrames = 480;
    int slack = 2;
    // GucciBot (2026-10-23): 2, anticroom's own since antics-counter beta.4
    // (the Accuracy preset turns Recovery Range on at 2); it was 8.
    int recoveryRange = 2;

    // CBF sub-tick windows. On, at anticroom's own default, since 2026-09-20:
    // anticroom confirmed the cube bug fixed in this source. The fix is visible here
    // -- a CBF leg is forced into Buffer mode, and bufferShiftValid() now
    // rejects a sub-tick shift that lands on or past a neighbouring input
    // (m_fineCrossedNeighbour), which is where dense cube inputs went wrong.
    bool subframeProbe = true;

    int64_t cbfInputHz = 24000;
    bool cbfWholeMarkers = true;
    int cbfReadoutThreshold = 4;
    bool cbfTickGround = true;
    double lstarRespawn = 0.0;
    double lstarTarget = 86400.0;
    // NaN GD's own coefficients, the same values the web calculator ships with
    // (nandl.pages.dev/calculator.js: kt/ku/kc) and the same ones C0nscious
    // hardcodes as DEFAULT_K_T/U/C. These were 0.0 here, which made the three
    // toggles inert -- switching one on multiplied by exp(0)=1 and changed
    // nothing, with no hint that a number was still needed.
    double lstarNerve = 0.0016520833717346;
    double lstarFatigue = 0.0002727763242154;
    double lstarCps = 0.2784421686721826;
    bool lstarUseNerve = false;
    bool lstarUseFatigue = false;
    bool lstarUseCps = false;
    bool subframeBisect = true;
    bool subframeAll = false;
    int subframeScanPercent = 5;
    // GucciBot (2026-10-23): Faster sub-tick search, from anticroom's
    // antics-counter beta.6 changelog ("Small CBF count speed optimization";
    // the changelog only, so the search is ours): a sub-tick pass starts from
    // the edges the whole-frame count found instead of walking out from the
    // input. Off: today's count, while the two are compared.
    bool fastSubtick = false;
    int tightThreshold = 4;
    bool jointSetupSweep = true;
    // GucciBot (2026-12-20): the Joint setup sweep's groups may also skip the
    // releases between presses (detectSetupGroups), which outside platformer
    // is what makes groups form at all (DenisGMD, 12-15). Off by default: it
    // changes those modes' counts.
    bool setupAcrossReleases = false;
    bool entrySweep = false;
    bool showSetupRange = true;
    bool markSetupVarying = false;
    bool setupHoldModes = true;
    bool showHzReadout = true;
    bool analysisVisuals = true;
    bool lockCamera = true;
    bool hideSpawnEffects = true;
    // GucciBot (2026-10-23): the Leg Trail, anticroom's idea from the
    // antics-counter changelog (beta.5, improved in beta.6): every test run
    // drawn in the level while a run counts. It only draws, so it's off by
    // default and changes no count.
    bool legTrail = false;
    int budgetMs = 8;
    bool adaptiveBudget = true;
    int budgetSharePercent = 35;
    int maxBudgetMs = 60;
    int stepBatch = 35;
    bool fullRangeSweep = false;
    // GucciBot (2026-10-23): Check Past Next Input, from anticroom's
    // antics-counter beta.7 changelog (experimental there too): a test runs on
    // to just before the input after the next one, so a death the shift causes
    // after the next input isn't missed. Off: today's count.
    bool checkPastNextInput = false;
    // GucciBot (2026-10-23): 2-player fixes, from anticroom's antics-counter
    // beta.4 and beta.6 changelogs (no source): how Calculate counts 2-player
    // macros and dual levels (FrameWindowAnalyzer::countsByPlayer and what
    // reads it). On by default since 2026-11-10 (Nigel): with them off,
    // player 2 got a wrong early edge in a test. Saved under a new key
    // (fwac_two_player_fixes2), so the false every older save holds doesn't
    // load over it; a choice made after -bw stays.
    bool twoPlayerFixes = true;
    // GucciBot (2026-11-10): Ship Steering, built from Antic's Counter
    // 1.0.0-beta.16's behavior (anticroom's; no source), on by default as
    // there: a ship click or release that kills you still counts if taps a
    // person could make keep you alive to the end of the plain test's leg (it
    // doesn't check a return to the macro's path). Reaction time: how long
    // after the mistimed input before steering may correct it; late shifts at
    // or past it count plainly.
    bool shipSteering = true;
    int steerReactionMs = 100;
    // GucciBot (2026-11-16): two experimental sub-tick rules, off by default
    // (Nigel's call; real play can't check them, since a game test moves
    // inputs by whole frames). From Antic's Counter 1.0.0-beta.17's changelog
    // ("some inputs weren't CBF-counted in CBF mode"; no source) and Nigel's
    // 647 run, where two tight inputs lost their sub-tick reading.
    // Mid-tick edges: a sub-tick count of a whole number of ticks plus one
    // slot (3.01) kept only the whole-frame window even with its edges inside
    // a tick (-0.41..+2.59); with this on, only a count whose edges are on
    // tick edges does.
    bool subtickOffTickEdges = false;
    // Steered sub-tick windows: when Ship Steering's whole-frame window is
    // wider than the sub-tick count, the mark took the steered whole window
    // and dropped the sub-tick edges; with this on it gets both: the earlier
    // and the later of each side's edges (4272: -0.94 and +3, 3.95).
    bool steerSubtickMerge = false;
    // GucciBot (2026-12-22): Dash orb releases (Nigel: a dash orb has two
    // timings, the click and the let-go, in every mode). A release that ends a
    // dash is measured whatever the three switches after it say
    // (release_rules.hpp).
    bool testDashReleases = true;
    bool testShipReleases = true;
    bool testAllReleases = false;
    bool orbAwareReleaseSkip = true;
    bool showLabels = true;
    bool showTotals = true;
    bool verbose = true;
    bool analysisOverlay = false;
    bool statePlayerDiff = false;
    bool showMarkers = true;
    bool showDesynced = false;
    bool showTiming = true;
    int subframeDecimals = 2;
    bool showHud = true;
    bool playSounds = true;
    float soundVolume = 1.f;
    float markerRadius = 11.f;
    // GucciBot (2026-11-16): how thick the plain ring's colored line is (its
    // dark edge is 2 wider). 2 is the thickness it always had. Saved only
    // once it's changed (fwstore's sparse keys), so a save that never touched
    // it stays as it was.
    float ringWidth = 2.f;

    // Circle skin: marker radius grows with the window instead of being one
    // fixed size, so how tight a click is reads at a glance without looking at
    // the number. Carried over from GucciBot 1.7.2, where it was Juice's.
    bool circleSkin = false;
    float circleSkinDotRadius = 5.f;
    float circleSkinRadiusPerFrame = 2.2f;
    float circleSkinMaxRadius = 60.f;

    // Scale of the tier-count HUD. Upstream hardcodes 0.6.
    float hudScale = 0.6f;

    // Only the on/off switch is ours. The solver's own inputs -- lstarTarget,
    // lstarRespawn and the three penalty terms -- are anticroom's fields
    // above, already here when the source came across; the readout is what
    // did not, because anticroom finished that part after sending it.
    bool lstarEnabled = true;
    // In-level readout, bottom left -- where NaN's own videos put it
    // ("the number on the bottom left of my videos", nandl.pages.dev FAQ).
    // This is the showcase-facing half of L*: without it the number only
    // exists inside the mod menu, which is no use on a recording.
    bool lstarHud = true;
    float lstarHudScale = 0.8f;
    float markerScale = 0.5f;
    std::vector<FrameWindowTier> tiers = {
        {1, 0, 1, "", "", {0.996f, 0.310f, 0.314f, 1.f}, true},
        {2, 2, 2, "", "", {1.000f, 0.702f, 0.333f, 1.f}, true},
        {3, 3, 3, "", "", {0.992f, 0.996f, 0.471f, 1.f}, true},
        {4, 4, 4, "", "", {0.996f, 0.996f, 0.996f, 1.f}, true},
        {5, 5, 6, "", "", {0.545f, 0.996f, 0.545f, 1.f}, true},
        {6, 7, 8, "", "", {0.553f, 0.780f, 0.996f, 1.f}, true},
        {7, 9, 10, "", "", {0.471f, 0.467f, 0.996f, 1.f}, true},
    };

    // --- anticroom's 2026-09-26 source drop ("slc count") -----------------
    // Dependent search: measures inputs whose window moves depending on where
    // the input before them landed, instead of treating every click alone.
    // GucciBot (2026-10-23): reworked after the antics-counter beta.6
    // changelog to tight inputs only, a few test runs each (framewindow.cpp,
    // above beginDependentPass). Still off by default.
    bool dependentSearch = false;
    // GucciBot: Juice's Alignment-Independent count as a suggestion for
    // suspicious clicks -- a strict window of suggestBelow frames or fewer
    // right after another input. The input before it moves up to suggestZ
    // frames either way. Calculate's own count is left as it is.
    bool suggestEnabled = true;
    int suggestBelow = 2;
    int suggestZ = 3;
    // GucciBot: a run longer than this many minutes stops where it is and keeps
    // what it measured (0: no cap).
    int timeCapMinutes = 0;
    // Turbo: spend a much bigger slice of each frame on the analysis. Faster,
    // at the cost of the game being close to frozen while it runs.
    bool turbo = false;
    int turboBudgetMs = 400;
    // Playhead labelling: hand-label the input under the playhead with a
    // window, or test it, without running a whole Calculate.
    int labelWindow = 1;
    float labelCbf = 0.f;
    int labelTestCount = 1;
    bool labelReleases = false;
    bool labelApply = false;
    bool labelTest = false;
    // (anticroom's showPrecision toggle is NOT a field here -- framewindow.hpp points
    // it at lstarHud above, so the in-level L* readout has one switch, not two.)
};

class SLSettings {
public:
    static SLSettings* get() {
        static SLSettings inst;
        return &inst;
    }

    FrameWindowSettings frameWindow;

    // Absense's (src/absense/): its trajectory, its pathfinder and the hitbox
    // colours its trajectory draws with, under the names its code uses.
    using TrajectorySettings = absense_settings::TrajectorySettings;
    using PathfinderSettings = absense_settings::PathfinderSettings;
    using HitboxSettings = absense_settings::HitboxSettings;
    TrajectorySettings trajectory;
    PathfinderSettings pathfinder;
    HitboxSettings hitboxes;

    // Silicate's defaults, verbatim.
    struct TrailBufferSettings {
        bool enabled = true;
        int objectId = 3610;
        float gap = 0.01f;
        bool useInnerHitbox = false;
        float fillRadius = 1.f;
        float columnWidth = 0.25f;
        float minBlockSize = 0.0025f;
        float maxScale = 100.f;
        bool sweepBetweenTicks = false;
        bool skipSolids = true;
        int maxObjects = 800000;
        int frameInterval = 1;
        float gateWidth = 30.f;
        float mergeTolerance = 0.5f;
        bool separatePlayers = true;
        int objectIdP2 = 3610;
        float breakDistance = 90.f;
        float startTrim = 0.f;
        float endTrim = 90.f;

        bool spikePlayer2 = false;
        int spikeObjectId = 8;
        float spikeGap = 0.1f;
        bool spikeBelow = true;
        bool spikeAbove = true;
        bool spikeLeft = true;
        bool spikeRight = true;
        int spikeEveryNth = 1;
        bool spikeAroundClicks = false;
        int spikeClickRadius = 2;
        bool spikeReleases = false;
    } trailBuffer;
};

// --- setting handles --------------------------------------------------------

// Silicate's SLValue is a named, persisted handle onto a settings field. Here
// it is just the pointer: persistence stays GucciBot's job, so the analyzer
// reads and writes live settings and whatever saves them keeps working. The
// key is retained because anticroom's UI and logs print it.
template <typename T>
class SLValue {
public:
    static std::shared_ptr<SLValue<T>> create(char const* key, T* backing) {
        return std::shared_ptr<SLValue<T>>(new SLValue<T>(key, backing));
    }

    T& inner() { return *m_backing; }
    T const& inner() const { return *m_backing; }
    std::string const& key() const { return m_key; }
    // Silicate tells a value's listeners it changed; here nothing listens --
    // GucciBot saves settings from its own UI.
    void notifyChange() {}

private:
    SLValue(char const* key, T* backing) : m_key(key), m_backing(backing) {}

    std::string m_key;
    T* m_backing = nullptr;
};

template <typename T>
using SLValuePtr = std::shared_ptr<SLValue<T>>;

// --- the bot ----------------------------------------------------------------

// The analyzer talks to Bot::get()->updater() / ->replaySystem(). Both are
// plain members on GucciEngine, and the member names inside them already
// match, so this is pure forwarding.
class Bot {
public:
    static Bot* get() {
        static Bot inst;
        return &inst;
    }

    gucci::GucciUpdater& updater() { return gucci::GucciEngine::get()->updater; }
    gucci::GucciReplaySystem& replaySystem() {
        return gucci::GucciEngine::get()->replay;
    }
    gucci::GucciPracticeFix& practiceFix() {
        return gucci::GucciEngine::get()->practiceFix;
    }

    // Silicate keeps the analyzer as a member of Bot. Here it is a function
    // local static defined in shim.cpp, because GucciBot.hpp cannot include
    // framewindow.hpp (framewindow.hpp includes this file, which includes
    // GucciBot.hpp) -- so it is forward declared and handed back by reference.
    FrameWindowAnalyzer& frameWindow();
    bool isPlaying() const { return gucci::GucciEngine::get()->isPlaying(); }

    // anticroom's return trip switches recording off while it walks the player
    // back, then on again on arrival. Same three modes, same meaning, so this
    // is forwarding rather than a translation.
    using Mode = gucci::GucciEngine::Mode;
    bool isRecording() const { return gucci::GucciEngine::get()->isRecording(); }

    // NOT a plain forward for Recording. Silicate's setMode(Recording) mid-level
    // resumes the macro where you stand; ours only flips the flag. The trip
    // switches back to Recording at the frame it walked the player to, and
    // doing that with a bare flag flip skips two things beginResumeRecording()
    // does: truncating the macro at this frame (so new inputs cannot interleave
    // with old ones after it), and releasing any button held at this point (so
    // a hold that was in progress when you pressed Test does not stick).
    // beginResumeRecording() refuses an empty macro, in which case there is
    // nothing to truncate and the plain switch is correct.
    void setMode(Mode m) {
        auto* gb = gucci::GucciEngine::get();
        if (m == Mode::Recording && gb->isPlaying() && PlayLayer::get() &&
            gb->beginResumeRecording())
            return;
        gb->setMode(m);
    }

    TrailBuffer& trailBuffer();

    // Absense's pathfinder stack, defined in absense/compat/bot.cpp.
    TrajectoryManager& trajectory();
    AbsensePathfinder& pathfinder();
    AbsAutoclicker& autoclicker();
    bool isEnabled() const { return gucci::GucciEngine::get()->enabled; }

private:
};
