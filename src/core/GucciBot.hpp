#pragma once

#define GB_BUILD_LABEL                                                                    \
    "2026-12-29-b (Frame Editor: two more fields for some macros. Show Trajectory: one more line, off by default)"

#include <Geode/Geode.hpp>
#include "core/geode_compat.hpp" // gucci::stdPath
#include <cmath>
#include "core/drawn_time.hpp"
#include "core/platform.hpp"
#include "core/portable_tps.hpp"
#include "core/tick_plan.hpp"
#include <filesystem>
#include <limits>
#include <memory>
#include <functional>
#include <forward_list>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <vector>

#include "core/action_types.hpp"
#include "core/running_tick.hpp"
#include "core/start_kind.hpp"
#include "tools/macro_ops.hpp"
#include "core/checkpoint_player.hpp"

using namespace geode::prelude;

namespace FMOD {
    class ChannelGroup;
}

// Everything below is GucciBot's own code -- namespaced so it doesn't
// collide with GD/Geode/library symbols. Geode's $modify(...) hook classes
// are declared OUTSIDE this namespace (Geode expects them in global scope)
// and reach in via `using namespace gucci;` in their own translation units.
namespace gucci::legacy {
    struct State;
}

namespace gucci {

    void logFrameIncrement(const char* callSite, uint32_t frame, PlayerObject* p = nullptr);
    // Writes into anticroom's analyzer log (guccibot_fw.log) from engine-side
    // code, so a run's diagnostics all land in one file in one order instead
    // of being split across two logs that have to be interleaved by hand.
    // Defined in analysis/ac/framewindow.cpp.
    void fwEngineLog(const std::string& line);
    // Dumps every PlayerObject field anticroom's statediff table knows about,
    // for one player, as name=hex lines. Used to diff a normal run against the
    // analyzer's capture at the exact frame they part company -- the slope log
    // only samples a dozen fields and the answer was not among them.
    // Defined in analysis/ac/framewindow.cpp, which owns the field table.
    std::vector<std::string> fwPlayerFieldDump(PlayerObject* p);

    class GucciScheduler {
    public:
        using JobId = uint64_t;
        struct Job {
            double interval;
            double elapsed;
            std::function<void()> fn;
        };

        JobId schedule(double interval, std::function<void()> fn);
        void unschedule(JobId id);
        void reschedule(JobId id, double interval);
        void update(float dt);

    private:
        std::unordered_map<JobId, Job> m_jobs;
        JobId m_nextId = 1;
    };

    struct SavedCheckpointState {
        GB_GD_MAP_COPY_ONLY(SavedCheckpointState)

        CheckpointObject* m_checkpoint = nullptr;
        uint64_t m_frameOffset = 0;

        SavedPlayerCheckpoint m_player1;
        SavedPlayerCheckpoint m_player2;

        GJGameState m_gameState;

        std::vector<GameObject*> m_brokenObjects;

        // GD's own fast-rand global (see hook_playlayer.cpp's
        // updateRandomSeedOnReset, address 0x6c2e90) only used to get
        // rewound to the value it had at the START OF THE ATTEMPT on every
        // reset, never to the value it actually had at a given checkpoint's
        // frame. Harmless for Calculate, which always replays the same
        // fixed macro the same way every time -- a real problem for a
        // future search-based feature (Pathfinder) that restores the SAME
        // checkpoint from many different explored branches, since any
        // RNG-consuming, physics-relevant object (e.g. a Random trigger)
        // between attempt-start and the checkpoint would desync downstream
        // otherwise. Captured/restored alongside everything else here.
        uint64_t m_rngState = 0;

        // Per-object Random-trigger states and the teleport RNG, captured
        // alongside m_rngState so a restore puts every random source back.
        std::vector<uint64_t> m_advRandStates;
        uint64_t m_teleportRandomState = 0;

        // Level simulation state, ported from Silicate 2026-09-20. GucciBot's
        // checkpoints restored the PLAYER faithfully and left the LEVEL where
        // it was, so after a restore the moving objects, trigger variance and
        // persistent item counters were still wherever the run had got to.
        // Replaying the macro from such a checkpoint then diverges -- the
        // player meets a world that is not the one it met the first time --
        // and anticroom's analyzer, which restores hundreds of times per run,
        // reported that as "the macro's own timing does not reproduce here"
        // and refused to measure the click at all. That is what made every
        // window past the first few come back desynced.
        // GD's own type (EffectManager::m_persistentItemCountMap): on Android
        // gd::unordered_map is not std::unordered_map, so no = between them.
        gd::unordered_map<int, int> m_persistentItemMap;
        std::array<float, 2000> m_varianceValues{};
        std::vector<GameObject*> m_calcNonEffectObjects;
        int m_calcNonEffectObjectsSize = 0;
        bool m_hasLevelState = false;
        // GucciBot (2026-12-22): the attempt's camera was one that waits at
        // the level's start (m_unk322a, core/start_kind.hpp).
        bool m_heldCamera = false;
        // GucciBot (2026-12-22): kept before the attempt's first tick, so the
        // camera's first step is still to come (m_unk3251, set by GD's reset):
        // a move locked to the camera makes it too, on a free start.
        bool m_firstCameraStep = false;

        // GucciPracticeFix::m_p2DualGravity at this checkpoint (Maintain
        // gravity's upright for player 2 in a 2-player dual). -1: not known
        // (no dual, or a checkpoint from before 2026-11-10).
        int m_p2DualGravity = -1;

        // What legacy/game.hpp's rules knew here; null while they're off.
        std::shared_ptr<legacy::State const> m_legacy;
    };

    struct StoredFrame {
        SavedCheckpointState state;
        uint64_t frame = 0;
        // Saved by saveBackstepFrame, whose caller retained the checkpoint
        // object for it: released when the entry is evicted, popped or
        // cleared. Entries other code pushes (Pathfinder's restore idiom)
        // belong to that code and are never released here.
        bool owned = false;
    };

    class GucciPracticeFix {
    public:
        std::vector<SavedCheckpointState> m_savedCheckpoints;
        std::vector<StoredFrame> m_storedFrames;
        // Store a backstep frame only every this many ticks (Silicate's
        // PracticeFix::m_storeEvery). 1 is every tick, as GucciBot always did;
        // Absense's pathfinder raises it for the length of a search.
        uint32_t m_storeEvery = 1;
        // Platformer checkpoints touched this attempt: the CheckpointObject GD
        // built (retained by storeCheckpoint) and the level's checkpoint object
        // that was touched (PlayLayer::m_activatedCheckpoint), as in Silicate.
        std::vector<std::pair<CheckpointObject*, CheckpointGameObject*>> m_platformerCheckpoints;

        bool m_loadCheckpoint = false;
        bool m_isBackstep = false;
        bool m_hasDiedNormally = false;
        bool m_shouldLoadPlatformer = false;

        // GucciBot (2026-11-10): Maintain gravity's upright for player 2 in a
        // 2-player level outside platformer: the gravity player 2 had when the
        // dual started (1 upside down, 0 not), as GD usually starts it upside
        // down. -1 while there is no dual. Taken each tick in
        // processQueuedButtons, cleared at every reset and put back from the
        // checkpoint a respawn restores.
        int m_p2DualGravity = -1;

        // GucciBot (2026-12-22): this reset put a waiting camera back
        // (applyCheckpoint), so GD's reset leaves out its spawn effect.
        bool m_heldPutBack = false;
        // And this one went back to before the first tick: GD's reset has
        // dropped the camera's first step by its end, so it's put back then.
        bool m_firstStepPutBack = false;

        SavedCheckpointState* m_forcedState = nullptr;

        // Live, cumulative list of objects GD has destroyed during the current
        // attempt (hook_gjbasegamelayer.cpp's destroyObject calls
        // registerBrokenObject on every one). Each checkpoint freezes its own
        // copy into SavedCheckpointState::m_brokenObjects; applyCheckpoint()
        // re-neutralizes (disabled+invisible) everything in that frozen list
        // after every restore. A destroyed object can't be trusted to behave
        // correctly if a restore brings level state back to before its
        // destruction. registerBrokenObject was a silent no-op stub for a long
        // time -- detection fired constantly and did nothing -- don't let this
        // regress back to that.
        std::vector<GameObject*> m_brokenObjects;

        // Advanced ("Random") trigger determinism, ported from Silicate
        // 2026-09-22. Each Random trigger keeps its own LCG state; this holds a
        // pointer to every one, so an attempt can reseed them all from the
        // macro's seed and a checkpoint can capture and restore them. Without
        // it a level with Random triggers takes a different branch on every
        // attempt and no macro through one is reproducible.
        struct SavedAdvRand {
            uint64_t* m_randomState;
            int m_uniqueID;
        };
        std::vector<SavedAdvRand> m_advancedRandom;

        void reseedAdvancedRandom(uint64_t attemptSeed) {
            for (auto& s : m_advancedRandom)
                if (s.m_randomState)
                    *s.m_randomState =
                        attemptSeed ^ (static_cast<uint64_t>(s.m_uniqueID) * 2137);
        }

        SavedCheckpointState createCheckpoint(CheckpointObject* cp, uint64_t frameOffset);
        void saveCurrent(CheckpointObject* cp, uint64_t frameOffset);
        void saveState(CheckpointObject* cp, uint64_t frameOffset);
        // Silicate's saveState: the backwards-stepping store and only that --
        // one entry per frame, at most m_maxBackstepFrames, oldest evicted.
        // (saveState above also files a practice checkpoint; Pathfinder relies
        // on that, so it stays as it is.)
        // inUpdate: taken from inside GD's update, where m_position can be old.
        void saveBackstepFrame(CheckpointObject* cp, uint64_t frameOffset, bool inUpdate);
        // Empties the store, releasing the entries saveBackstepFrame owns.
        void clearStoredFrames();
        // Both ported from Silicate 2026-09-20 during the analyzer port.
        // m_forcedState above was already here, declared and read by nothing --
        // the same half-a-mechanism pattern as registerBrokenObject (CLAUDE.md
        // section "Reference codebases"). resetWithState is the half that was
        // missing; the readers in hook_playlayer.cpp are the rest of it.
        void resetWithState(const SavedCheckpointState& state);
        void removeAll();
        void restorePreviousFrame(std::function<void(CheckpointObject*)> loadFn);
        void applyLatest();
        void applyCheckpoint(SavedCheckpointState& state);
        // Once a whole reset is over: puts back a gamemode, gravity, size or
        // speed that something else changed after `state` was restored. True
        // if there was one to put back.
        bool keepRestoredModes(SavedCheckpointState& state);
        void dropLastStoredFrame();
        // Empties the platformer checkpoints. `full` (a reset, a quit) also turns
        // each touched checkpoint off and releases what storeCheckpoint retained
        // (Silicate's clearPlatformer(true)), and empties the practice
        // checkpoints and the backstep store; without it (a level loading) the
        // list is only forgotten.
        void clearPlatformer(bool full);
        bool canRestoreState() const {
            return !m_storedFrames.empty();
        }
        // Platformer direction state, ported from Silicate 2026-09-22. This was
        // half-ported: the signature took a CCArray*, the only call site passed
        // nullptr, and the body was "(void)queuedButtons;". So the fields below
        // never existed and a checkpoint restore on a platformer level never
        // re-asserted which way the player was holding -- they stopped moving.
        // Same shape as registerBrokenObject and useFastLockDelta before it.
        bool m_p1Left = false;
        bool m_p1Right = false;
        bool m_p2Left = false;
        bool m_p2Right = false;

        void updatePlatformerInputs(gd::vector<PlayerButtonCommand>& inputs) {
            for (auto const& in : inputs) {
                bool& left = in.m_isPlayer2 ? m_p2Left : m_p1Left;
                bool& right = in.m_isPlayer2 ? m_p2Right : m_p1Right;
                if (in.m_button == PlayerButton::Left)
                    left = in.m_isPush;
                else if (in.m_button == PlayerButton::Right)
                    right = in.m_isPush;
            }
        }
        void registerBrokenObject(GameObject* obj) {
            m_brokenObjects.push_back(obj);
        }
    };

    struct MacroPathSample {
        float p1x = 0.f, p1y = 0.f;
        float p1XVel = 0.f, p1YVel = 0.f;
        float p1Rot = 0.f;
        bool p1OnGround = false, p1UpsideDown = false, p1Dashing = false;
        bool p1OrbDash = false, p1OrbNonDash = false;
        char gamemode1 = 'C';

        float p2x = 0.f, p2y = 0.f;
        float p2XVel = 0.f, p2YVel = 0.f;
        float p2Rot = 0.f;
        bool p2OnGround = false, p2UpsideDown = false, p2Dashing = false;
        bool p2OrbDash = false, p2OrbNonDash = false;
        char gamemode2 = 'C';

        bool hasP2 = false;
    };

    // Real per-attempt click scoring against a loaded macro's press/release
    // intervals. Each real click is matched to the nearest press or release
    // that hasn't already been claimed by an earlier click -- NOT the
    // nearest by raw time delta, which lets two close real clicks both match
    // the same macro press and silently over/under-count. answeredPress/
    // answeredRelease are parallel to whichever clickIntervalsSec vector this
    // score is scoring against; reset() re-sizes and clears both whenever the
    // loaded macro (or its interval count) changes.
    struct ClickIndicatorScore {
        std::vector<bool> answeredPress;
        std::vector<bool> answeredRelease;
        int perfect = 0, ok = 0, miss = 0;
        int lastDeltaFrames = 0;
        bool hasLastReading = false;

        void reset(size_t intervalCount) {
            answeredPress.assign(intervalCount, false);
            answeredRelease.assign(intervalCount, false);
            perfect = ok = miss = 0;
            hasLastReading = false;
        }
    };

    class GucciReplaySystem {
    public:
        gb::ActionAtom m_actionAtom;
        size_t m_inputIndex = 0;
        size_t getInputIndex() const { return m_inputIndex; }  // Silicate's name
        uint64_t m_startingSeed = 0;
        uint64_t m_startingSeedThisAttempt = 0;
        uint64_t m_shakeRandomState = 0;
        // Same idea as the shake state: GD's teleport portals consume RNG, and
        // a replay has to consume the same sequence. Ported 2026-09-22.
        uint64_t m_teleportRandomState = 0;
        std::string m_replayName = "";

        std::vector<MacroPathSample> m_pathSamples;
        bool m_pathSamplesDirty = false;
        void savePathSamplesNow();

        std::vector<std::pair<double, double>> m_clickIntervalsSec;
        double m_clickBarTps = 240.0;

        // The TPS the macro in memory starts at, as opposed to the TPS the
        // game is running now: the file's, or the one its recording began at
        // (onReset, takeRunningAttempt). Silicate keeps this; GucciBot's port
        // dropped it and kept only the TPS *actions* inside the atom, which
        // say when TPS changes mid-run but not what the macro started at.
        // It's what Save writes. Also used to warn when a macro recorded at
        // one rate is played back at another, which silently changes what
        // every frame window means.
        double m_initialTPS = 240.0;
        // GucciBot (2026-12-27): the next recording that starts over from the
        // beginning starts at the rate the game runs at then. Off only while
        // the macro in memory is that recording's own run: with TPS changes in
        // it, a restart goes back to the rate it began at (applyTpsAtIndex),
        // unless a rate was typed while nothing of a run was going, or the
        // Speed card's button says to keep this one.
        bool m_nextRunTakesRate = true;
        // Whether the macro's run began at a start position: taken at each
        // full restart while recording, read from the file on load, and
        // saved as GBR6_FROM_START_POS, which is what the Macro card's
        // start-position warning reads.
        bool m_recordedFromStartPos = false;
        // What the macro was made on (2026-11-17): GD's version and
        // GucciBot's, read from the file on load and written by Save. Empty =
        // not known (a macro from before this, or converted from another
        // bot), and stays so until something records on top of it. Recording
        // and the pathfinders stamp this game's (stampMadeHere).
        std::string m_madeOnGd;
        std::string m_madeWithGb;
        void stampMadeHere();
        // How the macro's run started, and the start rules it was recorded
        // under (2026-12-22, core/start_kind.hpp): read from the file, saved
        // with it, and taken from the running attempt when a recording begins
        // (stampStart). A playback starts each run the same way
        // (hook_playlayer.cpp, resetLevel).
        startkind::Kind m_startKind = startkind::Unknown;
        uint8_t m_startRules = 0;
        // The physics it was made with (GBR6Header::physics): a playback uses
        // the same (legacy::forMacro).
        uint8_t m_physics = 0;
        void stampStart();
        // Clears what the attempt before left that GD's reset doesn't, so a
        // run starts as it does on a level that just opened. For a run under
        // the start rules, right after GD's reset and before its first tick.
        void forgetLastAttempt(PlayLayer* pl);
        // The running attempt began with that still in it: every one does in
        // Off, but the one that opened the level.
        bool m_hasLeftovers = false;
        // For a macro that doesn't say how it started: what its own playbacks
        // showed, kept beside it as replays/sidecars/<file>.start.
        startkind::Learned m_startLearned;
        // The kind of start the running playback of the whole macro had.
        // Unknown in an attempt that isn't one: a respawn, a macro loaded or
        // Play switched on part way.
        startkind::Kind m_runStart = startkind::Unknown;
        startkind::Kind startToPlay() const {
            return m_startKind != startkind::Unknown ? m_startKind : m_startLearned.kind;
        }
        // That playback ended: it finished the level, or it died.
        void noteRunEnd(bool finished);
        // The attempt that's running becomes a new macro's own run: a
        // recording, or the pathfinder, starts in it from Off. Its start and
        // its random numbers are the macro's.
        void takeRunningAttempt(PlayLayer* pl);
        // Under the start rules everything GD draws from its shared random
        // state is the macro's too: this sets the state tick `frame` draws
        // from (hook_randtriggergameobject.cpp).
        bool seedsGdRandom() const;
        void seedGdRandom(uint32_t frame) const;
        // This attempt's random numbers aren't the loaded macro's: it began
        // in Off, which draws fresh ones, or the macro was loaded after it
        // began. Playback starting in it puts the macro's in
        // (seedRunningAttempt, from setMode).
        bool m_seedsNotMacros = false;
        void seedRunningAttempt();
        // GucciBot (2026-12-22): ...and that attempt didn't start the way the
        // macro's own run did, in a level where it matters: the level starts
        // over before any of the macro has played. Any reset
        // will do; restartToPlay makes one, from drawScene, once the level
        // runs (not in GD's pause menu, or while the level still opens).
        bool m_restartToPlay = false;
        void restartToPlay();
        // GucciBot (2026-11-24, 2.0.1): something was recorded into the macro
        // in memory, or a pathfinder made it (both stampMadeHere), since it
        // was last loaded or saved to its own file (m_savedFrom).
        bool m_madeSinceSave = false;
        // The macro in memory holds inputs no saved file has: a fresh
        // recording not saved yet, or one carried on from a saved macro and
        // not saved since. An import doesn't select over it (ui/shell.cpp).
        bool hasUnsavedInputs() const {
            return !m_actionAtom.empty() && (m_savedFrom.empty() || m_madeSinceSave);
        }
        // The Macro card's note when the macro was made on another GD
        // version; "" when it wasn't, or nobody knows.
        std::string gdVersionWarning() const;
        void buildClickIntervals(double tps);

        float m_trainerBestX = 0.f;
        void saveTrainerProgressNow();

        bool m_mirrorInputs = false;
        bool m_mirrorInverted = false;
        bool m_maintainGravity = false;
        // Silicate's "Ignore inputs": while a macro plays, the player's own
        // presses are dropped (processQueuedButtons) and only the macro's
        // reach the game. On by default, as in Silicate (Nigel, 2026-10-28).
        bool m_ignoreInputs = true;
        // anticroom's SCBF (replay/scbf_input.hpp). CBF Recording places each
        // live press at the point in the tick it really arrived; Tick
        // Splitting is the on/off for actually splitting the tick -- off
        // records on the edge as usual, so it can be bound to a key and used
        // only for the inputs that need it. Both anticroom's defaults.
        bool m_scbfRecording = false;
        bool m_scbfTickSplit = true;
        // Sub-tick frame advance (replay/subtick_preview.hpp): stepping while
        // paused moves through the tick in this many splits. anticroom's defaults.
        bool m_subtickPreview = false;
        int m_subtickSplits = 24000;
        bool m_forceNextInput = false;
        bool m_flipProcessingInputs = false;

        std::unordered_map<int, gb::Action> m_lastInputs;

        GucciScheduler::JobId m_autosaveJobId = 0;

        [[nodiscard]] std::optional<gb::Action> getCurrentQueuedInput() const;
        [[nodiscard]] std::optional<gb::Action> getNextInput(uint32_t frame);
        // GucciBot (2026-12-22): the macro restarts the attempt by itself on
        // `frame`, and that's played between two ticks, where it was recorded
        // (playOwnRestart, hook_gjbasegamelayer.cpp): under the start rules.
        [[nodiscard]] bool ownRestartAt(uint32_t frame) const;
        // GucciBot (2026-12-22): the i-th action playback still has to hand
        // over, in the order it goes by, or nullptr past the last.
        [[nodiscard]] gb::Action const* upcoming(size_t i) const;

        // GucciBot (2026-11-10): the index of the action getNextInput handed out
        // last (Ship Steering's gate). Read only.
        size_t lastHandedIndex() const {
            if (this->dispatchByOrder())
                return m_dispatchCursor > 0 && m_dispatchCursor <= m_dispatchOrder.size()
                           ? m_dispatchOrder[m_dispatchCursor - 1]
                           : static_cast<size_t>(-1);
            return m_inputIndex > 0 ? m_inputIndex - 1 : static_cast<size_t>(-1);
        }

        // GucciBot (2026-12-22): the first TPS change the macro has on the
        // ticks `from` to `last` (the frames their clicks are stored at), from
        // the action at the index on; `next` is the next tick to run
        // (tickplan::firstChange).
        [[nodiscard]] std::optional<tickplan::Change> tpsChangeIn(uint32_t next, uint32_t from, uint32_t last) const;

        void advanceInputIndex() {
            if (this->dispatchByOrder()) {
                m_inputIndex = ++m_dispatchCursor;
                return;
            }
            m_inputIndex++;
        }

        // GucciBot (2026-10-23): Calculate's 2-player fixes (anticroom's
        // antics-counter beta.6 changelog, "Fixed inputs getting skipped while
        // counting 2-player macros"; no source). Playback hands the actions
        // out in their order in the macro, each only on its own frame. A test
        // that moved one player's input past the other player's left the
        // action at the index on a frame already gone: it never played, and
        // nothing after it did either, for both players.
        //
        // While Calculate runs with its 2-player fixes in a 2-player level, or
        // on a macro with TPS changes (FrameWindowAnalyzer::dispatchesByFrame), it
        // fills m_dispatchOrder: every action's index, in frame order (within
        // a frame, the macro's own order), walked by m_dispatchCursor. The
        // cursor then stands in for the index in getCurrentQueuedInput,
        // getNextInput, advanceInputIndex and onReset, and m_inputIndex is
        // kept equal to it - how many actions have been handed out - so what
        // reads m_inputIndex (the HUD, Assistant Access, the log) sees what it
        // always did for a macro in frame order. Empty: the old path, as it
        // was. seatDispatchOrder rebuilds the order whenever the frames no
        // longer give it, then puts the cursor on the first action after
        // `frame`; clearDispatchOrder empties it when the run ends.
        std::vector<size_t> m_dispatchOrder;
        size_t m_dispatchCursor = 0;
        bool dispatchByOrder() const;
        void seatDispatchOrder(uint32_t frame);
        // How many actions of the order are on or before `frame`.
        size_t dispatchDueBy(uint32_t frame) const;
        void clearDispatchOrder();
        void onReset(uint32_t respawnFrame, uint32_t deathFrame);
        void releaseButtonsNotHeldAfterRespawn(uint32_t frame);
        // Silicate's signature. GucciBot added deathFrame, which is used only
        // in this function's log lines -- respawnFrame does all the actual
        // work -- so passing the same frame for both is faithful, not a
        // shortcut. Kept so Silicate-side code (the ported analyzer) calls
        // this unmodified.
        void onReset(uint32_t frame) {
            this->onReset(frame, frame);
        }
        void onExit() {
            m_inputIndex = 0;
        }

        bool hasFlippedControls() {
            return GameManager::get()->getGameVariable("0010");
        }
        // "Flip 2-Player Controls". addInputToReplay stores a button side
        // flipped by it, and playback queues a stored flag flipped by it again
        // (playerFlipped(flag)), so a flag is played on the side it was
        // recorded from while the setting stays as it was. Off, it returns its
        // argument. Which player GD hands that side to depends on the level:
        // see sideFor and flagMovesPlayer2.
        bool playerFlipped(bool player2) {
            return player2 ^ hasFlippedControls();
        }
        // The side to give GD (queueButton's isPlayer2, or the opposite of
        // handleButton's isPlayer1) to press or release player 2 (or 1)
        // itself. GJBaseGameLayer::handleButton (2.2081 Windows 0x2338e0)
        // hands a side to the other player while the setting is on, but only
        // outside platformer: it skips the flip while m_isPlatformer is set
        // (processQueuedButtons passes the queue's side straight in, and
        // UILayer's keys queue fixed sides). So in a 2-player level it is
        // playerFlipped outside platformer, and the player's own side in a
        // platformer (Force platformer included). In a 1-player level a side
        // picks no player -- a click moves player 1, and player 2 with it in
        // a dual -- so it stays the player's own, as with the setting off.
        bool sideFor(GJBaseGameLayer* layer, bool player2) {
            bool const twoPlayer =
                layer && layer->m_levelSettings && layer->m_levelSettings->m_twoPlayerMode;
            return (twoPlayer && !layer->m_isPlatformer) ? playerFlipped(player2) : player2;
        }
        // The player a stored flag moves when it is played now (true: player
        // 2). Playback queues playerFlipped(flag). Outside platformer GD flips
        // that side back by the setting, so in a 2-player level the flag names
        // the player whatever the setting is; in a platformer GD doesn't, so
        // the side played is the player: playerFlipped(flag). In a 1-player
        // level a click moves player 1 (and player 2 with it in a dual): false.
        bool flagMovesPlayer2(GJBaseGameLayer* layer, bool flag) {
            bool const twoPlayer =
                layer && layer->m_levelSettings && layer->m_levelSettings->m_twoPlayerMode;
            return twoPlayer && (layer->m_isPlatformer ? playerFlipped(flag) : flag);
        }
        // The player a button side moves (true: player 2), as GD hands it
        // over (see sideFor): in a 2-player level the other player's while
        // the setting is on, outside platformer; in a 1-player level player 1
        // (and player 2 with it in a dual): false.
        bool sideMovesPlayer2(GJBaseGameLayer* layer, bool side) {
            bool const twoPlayer =
                layer && layer->m_levelSettings && layer->m_levelSettings->m_twoPlayerMode;
            return twoPlayer && (layer->m_isPlatformer ? side : playerFlipped(side));
        }

        // True when the macro file was written (false: the write failed, or
        // noOverwrite found one there).
        bool save(const std::filesystem::path& path, bool noOverwrite = false);
        void load(const std::filesystem::path& path);
        std::filesystem::path getCurrentPath() const;
        // The file the last load read. getCurrentPath prefers it while it still
        // names the loaded macro: one name may be saved under several themes
        // (zz.juice and zz.solar), and the name alone picked whichever came
        // first in the extension list.
        std::filesystem::path m_loadedPath;
        // GucciBot (2026-11-16): the saved file the macro in memory came from
        // (loaded, or last saved to under the Name box's name); empty for a
        // fresh recording (Record from the menu, not carrying on from a macro
        // that plays: setModeFromMenu). A Save to this file writes over it;
        // a Save over any other macro's file asks first (tools/save_target.hpp).
        std::filesystem::path m_savedFrom;
        // The level that file's macro was recorded on (its header's level
        // name). A recording that starts over on another level is a fresh
        // macro, not that file's (onReset, Absense's Pathfinder start).
        std::string m_savedFromLevel;
        // Forgets m_savedFrom when the macro in memory is no longer that
        // file's: a recording starting over on a level other than
        // m_savedFromLevel. `level` is the current level's name.
        void forgetSourceIfOtherLevel(std::string const& level);
        void backupExisting(const std::filesystem::path& path);
    };

    class GucciUpdater {
    public:
        double m_tps = 240.0;

        // Input FPS (anticroom's, 2026-09-26 drop). While recording, an input
        // may only land on a tick where a new FRAME would start at this rate --
        // the way the game itself only reads input once per drawn frame. 120 on
        // 240 TPS allows every second tick. 0 disables it, and so does any
        // value at or above the TPS, since then every tick is a frame.
        double m_inputFps = 0.0;
        bool inputFpsActive() const { return m_inputFps > 0.0 && m_inputFps < m_tps; }
        bool isInputTick(uint32_t tick) const {
            if (!this->inputFpsActive() || tick == 0)
                return true;
            double const ratio = m_inputFps / m_tps;
            auto const frameOf = [ratio](uint32_t t) {
                return std::floor(static_cast<double>(t) * ratio + 1e-9);
            };
            return frameOf(tick) != frameOf(tick - 1);
        }
        // Counts level resets. Anything that stashes state across a frame
        // boundary compares it to know whether a reset happened in between.
        uint32_t m_resetCount = 0;
        double m_speedhack = 1.0;
        double m_tpsOverflow = 0.0;
        // The level time GD's animations got with Frame extrapolation on
        // (hook_playlayer.cpp's updateVisibility). A reset starts it over.
        DrawnTime m_drawnTime;
        bool m_shouldRender = true;
        bool m_realTime = false;
        uint32_t m_maxUPR = 10;
        // Silicate's Dynamic UPR: instead of the fixed m_maxUPR cap, time how
        // long a tick actually takes and allow as many per drawn frame as fit
        // in 1/m_fpsTarget seconds. Only matters with Real Time off. Silicate
        // defaults it on (with Real Time on); off here keeps GucciBot's
        // pacing as it was.
        bool m_dynamicUpr = false;
        double m_fpsTarget = 60.0;
        uint32_t m_stepLimit = 10;
        // Silicate's Use Visual Updates: "Scale with the tick rate" under
        // Hacks > Frame pacing > Fixed. Fixed pacing's cap is multiplied by
        // the tick rate over GD's FPS cap, so it keeps up with a high tick
        // rate. Nothing could switch it on until 2026-10-30; on by default
        // since 2026-11-01, as in Silicate (Nigel's call, GitHub issue #30:
        // 1,000 TPS ran at 60% speed on a 60 FPS phone under the plain cap of
        // 10). Saved under updater_visual_updates2 (savedVisualUpdates).
        bool m_useVisualUpdates = true;
        // What Fixed pacing's cap is multiplied by: 1 unless m_useVisualUpdates
        // is on. calculateSteps applies it, and the HUD's tick limit shows it.
        int visualUpdateFactor() const;
        // The switch as saved, and saving it. A missing key is on, and is
        // read without writing anything into the save. The old key
        // (updater_visual_updates) holds the off the switch was saved with
        // while it started off, so nothing reads it.
        static bool savedVisualUpdates();
        static void saveVisualUpdates(bool on);

        uint32_t m_frame = 0;
        uint64_t m_frameOnLastAttempt = 0;
        // The kind of start GD's reset must give the attempt, only while that
        // reset runs (PlayLayer::resetLevel to resetLevelVariables). Unknown:
        // GD's own.
        startkind::Kind m_forceStart = startkind::Unknown;
        // That reset starts an attempt of a macro under the start rules: its
        // run's first, or the next one after a death or restart inside the
        // macro.
        bool m_ruledReset = false;
        int totalStepCount = 1;
        int estimatedStepCount = 1;
        float m_lastTfp = 0.f;
        // Tick diagnostics, off by default: every frame-counter change in
        // guccibot_frameinc.log, and every input playback hands over in
        // guccibot_slope.log. Saved as debug_tick_logs; Settings >
        // Diagnostics > Log frame increments: for a session chasing a desync.
        bool m_logFrameIncrements = false;

        bool m_lockDelta = true;

        bool m_paused = false;
        bool m_stepOnce_ = false;
        bool m_onlyRefresh = false;

        // Used by anticroom's analyzer. m_analysisBatch: how many physics
        // steps Calculate runs in one update (runUpdates; GD runs them through
        // the step-count midhooks on Windows, getModifiedDelta elsewhere).
        // m_droppedTimeFrame: the first frame where calculateSteps dropped
        // game time while recording (noteDroppedTime), UINT32_MAX for none.
        // Cleared when a recording starts over, when a respawn cuts the
        // macro back past it, and when a macro loads. Calculate warns on it,
        // because a macro recorded through a drop may not replay.
        uint32_t m_analysisBatch = 0;
        uint32_t m_droppedTimeFrame = UINT32_MAX;
        void noteDroppedTime();

        bool m_backwardsStepping = false;
        bool m_ssbFix = true;
        bool m_extrapolateFrames = false;

        // High TPS Precision, ported from Silicate 2026-09-22. GD quantises
        // y-velocity to 0.001, which is a fixed step regardless of tick rate --
        // so running above the rate a macro was recorded at throws away
        // precision the extra ticks were supposed to buy. This scales the
        // quantum by recordedTps/currentTps. Default OFF: it changes physics,
        // and nothing recorded before it existed was made under it.
        bool m_highTpsPrecision = false;
        bool m_speedhackAudio = false;
        bool m_allowedToProcessActions = true;

        bool m_canDie = false;
        bool m_inputIsDeath = false;
        bool m_fullReset = false;
        bool m_expectsDeath = false;
        bool m_isAutoFlipped = false;
        bool m_predicting = false;

        bool m_preventDeath = false;
        // Prevent death steps back through the same store as Backwards
        // stepping (tickStartWork, backwardsStep), so the store is kept
        // whenever either is on: same store, same cap (m_maxBackstepFrames),
        // same memory. Until 2026-11-15 it needed Backwards stepping on too,
        // and without it a death only paused the game, dead. The menu's step
        // back, the MCP step and Find the best tick still need Backwards
        // stepping itself. A run that switches Backwards stepping off to keep
        // its own ticks out of the store (the judge, Calculate's trip back)
        // sets m_holdStepBackStore as well, so Prevent death doesn't fill it
        // under them.
        bool m_holdStepBackStore = false;
        bool keepsStepBacks() const {
            return m_backwardsStepping || (m_preventDeath && !m_holdStepBackStore);
        }
#if !GB_NATIVE_ENGINE
        // GucciBot (2026-12-22): keeps the state a step back goes to, right
        // before GD's update (gdUpdateSteps, hook_gjbasegamelayer.cpp), on the
        // builds with no midhook at the top of GD's step.
        void keepStepBackState();
#endif
        bool m_autoFlipOnDeath = false;
        // Silicate's two Prevent Death extras. Both were declared here and
        // read by nothing until 2026-09-27.
        //   m_fullGamePrediction  "Use trajectory instead": look a few ticks
        //                         ahead every tick and pause BEFORE the death,
        //                         instead of stepping back after it.
        //   m_acceptablePrediction  the share of the look-ahead a tick must
        //                         survive for findBestFrameCandidate to stop.
        bool m_fullGamePrediction = false;
        float m_acceptablePrediction = 0.9f;
        // Silicate's "Best tick for the next input".
        void findBestFrameCandidate();

        int m_respawnTimer = 0;
        uint32_t m_maxBackstepFrames = 60;

        cocos2d::CCPoint m_lastCameraPos;
        cocos2d::CCPoint m_currentCameraPos;
        float m_lastPlayerX = 0.f;
        float m_currentPlayerX = 0.f;

        std::forward_list<std::function<void(float)>> m_frozenScheduledFunctions;

        double getPhysicsDt() const {
            return 1.0 / m_tps;
        }
        // Silicate's name for m_tps, which Absense's pathfinder uses.
        double getTps() const { return m_tps; }
        // Wall-clock seconds this frame stood still while Absense's pathfinder
        // thought (set in drawScene, spent in calculateSteps).
        double m_frozenSeconds = 0.0;
        // gucci_run_to: pause once the frame counter reaches this (0 = off).
        uint32_t m_pauseAtFrame = 0;
        float getTimeWarp() const;
        // The level time one tick covers. A slow-motion trigger shortens it,
        // as in GD's own getModifiedDelta (2.2081 Windows, 0x2377b0); a
        // speed-up runs more ticks instead of longer ones.
        double getTickTime() const {
            return getPhysicsDt() * std::fmin(getTimeWarp(), 1.0f);
        }
        uint32_t getFrame() const;
        // The tick GD is in the middle of, one number in every build, where
        // getFrame() has or hasn't counted it yet (core/running_tick.hpp).
        uint32_t getRunningTick() const;
        RunningTick m_runningTick;
        // That number for the tick the player last died in (destroyPlayer).
        uint32_t m_deathTick = 0;

        void incrementFrame() {
            m_frame++;
        }
        void resetFrame() {
            m_frame = 0;
        }
        void setFrame(uint32_t f) {
            m_frame = f;
        }
        void setTps(double tps) {
#if !GB_NATIVE_ENGINE
            // Off Windows GD runs 240, or any rate it takes as one physics
            // step per tick; others fall back to 240 (core/portable_tps.hpp).
            if (tps > 0.0)
                tps = portable_tps::resolve(tps);
#endif
            if (tps > 0.0)
                m_tps = tps;
        }
        void setPaused(bool p) {
            m_paused = p;
        }
        void togglePaused() {
            m_paused = !m_paused;
        }
        bool consumeStep() {
            bool s = m_stepOnce_;
            m_stepOnce_ = false;
            return s;
        }
        // Arms a single frame advance. GucciBot's own callers set m_stepOnce_
        // directly; this is the name anticroom's analyzer asks for, and it is
        // the same one-shot flag consumeStep() drains.
        void stepOnce() {
            m_stepOnce_ = true;
        }
        // A frame-advance step the USER asked for (key or button). With the
        // sub-tick preview on, it moves through the tick in splits first and
        // only the last one runs the tick; stepOnce() above is the raw one-shot
        // the bot's own code uses.
        void userStepForward();
        // True when it did something (moved back in the tick, or rewound).
        bool userStepBack();
        bool isPaused() const {
            return m_paused;
        }
        bool isLockDelta() const {
            return m_lockDelta;
        }
        // Silicate's lock-delta modes. Performance hands GD one update
        // covering several physics steps and lets it sub-step internally, the
        // way it does without the bot; Accuracy drives one step per update.
        // GucciBot ported the midhooks that implement Performance but never
        // this enum, and stubbed useFastLockDelta() to return false -- so the
        // fast path was unreachable and the two midhooks gated on it
        // (physStepCount, restorePhysDt) have been dead since the port.
        enum class LockDeltaMode { Performance = 0, Accuracy = 1 };
        // Defaults to Accuracy, which is exactly today's behaviour. Performance
        // was removed deliberately on 2026-08-20 (commit 8d0c686): Juice
        // measured it undercounting the frame number, because its catch-up path
        // collapses several ticks into one scheduler update while the frame
        // counter increments once. That reason still stands for normal play, so
        // this is restored as an opt-in switch to test the slope bug with, NOT
        // as a default. Do not flip the default without re-testing frame drift.
        LockDeltaMode m_lockDeltaMode = LockDeltaMode::Accuracy;

        bool useFastLockDelta() const;

        // GucciBot (2026-12-22): a TPS change in a macro belongs to one tick,
        // the one whose clicks are stored at its frame, and that tick is the
        // first at the new rate: a recording writes it so (recordTpsChange).
        // Playback hands the macro's actions over inside a tick, after GD was
        // given that tick's length, so a change taken there came one tick
        // late. It's taken here now, right before the tick it belongs to.
        //
        // The frame the next tick's actions are stored at.
        uint32_t nextTickFrame() const;
        // The first change on the ticks `from` to `last` while a macro plays.
        std::optional<tickplan::Change> tpsChangeIn(uint32_t from, uint32_t last) const;
        // Right before a tick runs: puts in the rate the macro changes to on
        // it. True when it had one.
        bool takeTpsChange();
        // How long the next tick will be, with a change on it counted.
        double nextTickDt() const;
        // Of the next `atMost` ticks, how many run at the next one's rate.
        uint32_t ticksAtOneRate(uint32_t atMost) const;

        // Counts the ticks this drawn frame runs. `goOn`: past a TPS change in
        // the macro too, for a caller that takes each change right before its
        // tick (takeTpsChange); without it the ticks end before the next
        // change. `ran`: how many of the frame's ticks have run already.
        void calculateSteps(float dt, float targetDt, bool goOn = false, int ran = 0);
        void breakLoop();
        void runUpdates(std::function<void(float)> update, float realDt, bool frozen);
        void runFrozenTick();
        void backwardsStep(int n = 1);
        void updateAudioSpeedhack();
        void scheduleFrozenFunction(std::function<void(float)> fn) {
            m_frozenScheduledFunctions.push_front(fn);
        }
    };

    struct HudConfig {
        bool enabled = false;
        bool showFrame = true;
        bool showTPS = false;
        bool showX = false;
        bool showY = false;
        bool showXVel = false;
        bool showYVel = false;
        bool showRot = false;
        bool showState = false;
        // Silicate's debug labels that the HUD did not have (2026-09-27).
        bool showOnGround = false;
        bool showGameTick = false;
        bool showSpeed = false;
        bool showGravity = false;
        bool showAlive = false;
        bool showCheckpoints = false;
        bool showLevelTime = false;
        bool showTimeWarp = false;
        bool showRandom = false;
        bool showActionIndex = false;
        bool showIntentional = false;
        bool showTickLimit = false;
        bool showLastInput = false;
        bool showOrbs = false;
        bool showCPS = false;
        bool showMaxCPS = false;
        bool bigFont = false;
        bool outline = false;  // a black edge around the Chat font
        float scale = 1.0f;
        float opacity = 1.0f;
        int anchor = 0;
    };

    struct BotSettingsPreset {
        std::string name;
        double tps = 240.0;
        double speedhack = 1.0;
        bool lockDelta = true;
        int lockDeltaMode = 0;
        bool backwardsStepping = false;
        uint32_t maxBackstepFrames = 60;
        bool ssbFix = true;
        bool extrapolateFrames = false;
        bool preventDeath = false;
        bool autoFlipOnDeath = false;
        bool maintainGravity = false;
        bool mirrorInputs = false;
        bool noclip = false;
        double autosaveInterval = 60.0;
        bool autosaveAtInterval = false;
        bool autosaveAtLevelEnd = false;
    };

    class GucciEngine {
    public:
        static GucciEngine* get() {
            static GucciEngine inst;
            return &inst;
        }

        enum class Mode { Idle, Recording, Playing };

        GucciUpdater updater;
        GucciReplaySystem replay;
        GucciPracticeFix practiceFix;
        GucciScheduler scheduler;
        HudConfig hud;

        bool enabled = false;
        // Another bot GucciBot can't run alongside is enabled (ToastyReplay
        // Lite or Silicate; core/standdown.hpp has the list and why): GucciBot
        // stands down for this launch and says why instead of letting the
        // crash happen. Set once in initialize(); Geode can't toggle a mod
        // without a restart.
        //
        // GucciBot used to REQUIRE ToastyReplay Lite to be installed -- the
        // condition of its 2026-09-05 public release. Nigel dropped that on
        // 2026-09-28. Installed-but-disabled, or not installed at all, both
        // run normally now; only running both at once is refused.
        bool standingDown = false;
        // Shown at startup (initialize()) and again whenever someone tries to
        // open the menu while standing down (hacks/keybinds.cpp), since the
        // startup one is easy to miss.
        static void showStandDownNotification();
        Mode mode = Mode::Idle;
        double userTpsSaved = 0.0;
        std::string replayName = "";

        bool isIdle() const {
            return mode == Mode::Idle;
        }
        bool isRecording() const {
            return mode == Mode::Recording;
        }
        // True while anticroom's frame-window analyzer owns the run.
        //
        // Nigel's standing rule, 2026-09-20: where anything GucciBot does
        // conflicts with what the analyzer needs, the analyzer wins. A leg
        // only means something if it reproduces the macro exactly, so while
        // one is running nothing else may inject inputs, reset the level, or
        // spend the frame budget on decoration.
        //
        // Defined in engine_core.cpp, since GucciBot.hpp cannot see the
        // analyzer's header (it includes this one).
        bool analyzerOwnsRun() const;

        bool isPlaying() const {
            return mode == Mode::Playing;
        }
        void setMode(Mode m);
        bool beginResumeRecording();
        bool beginRecordingFromOff();
        // The Mode switch on the Macro page and in Compact Mode (GitHub issue
        // #32). Record while a macro plays in a level carries on from the
        // current frame (beginResumeRecording): the rest of the macro is cut
        // and any button it holds is let go. Record from Off in a level with a
        // macro loaded drops that macro and starts a fresh recording
        // (beginRecordingFromOff). Not while Calculate measures or
        // walks back, or the Classic Pathfinder runs: those runs play the
        // macro. Anything else is setMode.
        void setModeFromMenu(Mode m);

        bool noclipEnabled = false;
        bool noclipDeathFlash = true;
        float noclipThreshold = 0.f;
        float noclipDeathColorR = 1.f;
        float noclipDeathColorG = 0.3f;
        float noclipDeathColorB = 0.3f;
        bool noclipDeathBlocked = false;
        float noclipAccuracy = 0.f;

        bool hackHideAttempts = false;
        bool hackHidePercentage = false;
        bool hackNoSpikeFlash = false;
        // Icon hack (hacks/icon_hack.cpp): every icon, color and garage item
        // usable while on. Only looks, so not a cheat.
        bool hackIconHack = false;
        bool hackAutoRetry = false;
        float hackAutoRetryDelay = 0.5f;
        bool hackRespawnInstant = false;
        bool hackForcePlatformer = false;
        bool forcedPlatformer = false;  // the open level was forced (not saved; safe mode reads it)
        bool noclipAccuracyVisible = false;

        bool showHitboxes = false;
        bool hitboxTrail = false;
        bool hitboxOnDeath = false;
        int hitboxTrailLength = 240;
        bool pathPreview = false;
        int pathLength = 240;
        // Silicate's "account for moved objects": run GD's own move-trigger
        // step during a prediction so moving platforms and hazards are where
        // they will be, not frozen where they are now. Off by default -- it
        // costs frames. Step Interval runs the move step every N predicted
        // frames instead of every one, trading accuracy for speed.
        bool pathMovingObjects = true;
        int pathMoveStepInterval = 1;
        // The spam line beside them: clicking over and over from here on, each
        // click held and let go for this many ticks.
        bool pathSpam = false;
        int pathSpamHold = 1;
        int pathSpamRelease = 1;
        // Pathfinder v2 step 1: draw, per frame, whether pressing would change
        // anything at all from here. Diagnostic only -- the search does not
        // consult it yet. See the Pathfinder tab.
        // Set while GucciBot sends GD a button event of its own -- the jump
        // releases at the start of an editor playtest -- so the recorder does
        // not store it as a real input.
        bool suppressInputCapture = false;
        bool pfAgencyDebug = false;
        bool pfAgencyValid = false;
        bool pfAgencyMatters = false;
        float pfAgencyDivergence = 0.0f;
        int pfAgencyHoldSurvived = 0;
        int pfAgencyReleaseSurvived = 0;
        bool survivalIndicator = false;
        int indicatorLookahead = 20;
        int indicatorStyle = 0;
        float indicatorOpacity = 0.9f;
        float indicatorSafeColorR = 0.25f, indicatorSafeColorG = 0.95f, indicatorSafeColorB = 0.35f;
        float indicatorDangerColorR = 0.95f, indicatorDangerColorG = 0.25f,
              indicatorDangerColorB = 0.25f;
        bool indicatorSoundEnabled = false;
        bool indicatorFlashEnabled = true;
        bool accuracyHudEnabled = false;
        int accuracyGoodClicks = 0;
        int accuracyTotalClicks = 0;
        int currentStreak = 0;
        int bestStreak = 0;

        bool showMacroPath = false;
        float macroPathMarkerSize = 8.f;
        float macroPathLineOpacity = 0.6f;

        // Macro path's "Only up to your best" (Settings key trainer_reveal):
        // off for a new install since 2.0.1 (Nigel's D11, 2026-11-22), so the
        // whole path shows; a saved choice loads over this.
        bool trainerRevealEnabled = false;
        float trainerRevealBuffer = 40.f;

        std::string jupiterNotes;
        std::string jupiterSegmentsRaw;

        struct TrainerMacroData {
            bool loaded = false;
            std::string levelName;
            int32_t levelId = 0;
            std::vector<std::pair<double, double>> clickIntervalsSec;
            double clickBarTps = 240.0;
            std::vector<MacroPathSample> pathSamples;
            // GucciBot (2026-11-17, the Trainer's lane): one per entry of
            // clickIntervalsSec, in the same order, when the loader knows it:
            // the click's frames, its player, and Calculate's windows for its
            // press and release from the macro's windows file (ticks; 0 = not
            // counted). Empty when the loader doesn't fill it (the JMF macro).
            struct ClickInfo {
                uint32_t pressFrame = 0;
                uint32_t releaseFrame = 0;
                bool player2 = false;
                uint8_t button = 1;  // 1 jump, 2 left, 3 right
                float pressWindow = 0.f;
                float releaseWindow = 0.f;
                // The shifts, in ticks, Calculate found still live (low..high).
                int pressLow = 0, pressHigh = 0;
                int releaseLow = 0, releaseHigh = 0;
                // Every shift Calculate tried lived: the timing hardly matters.
                bool pressFree = false, releaseFree = false;
                // A CBF window under a tick, or not a whole number of ticks.
                bool pressSubTick = false, releaseSubTick = false;
            };
            std::vector<ClickInfo> clicks;
            int windowsCounted = 0;  // presses and releases with a window
            // Bumped on every load, so what is built from the macro knows to
            // build again.
            uint64_t generation = 0;
        };
        TrainerMacroData jupiterMacro;

        bool jupiterClickBarPaused = true;
        double jupiterClickBarPosSec = 0.0;
        double jupiterClickBarLastRealTime = 0.0;

        bool jupiterClickBarLoop = false;

        bool jupiterClickBarPageVisible = false;

        std::vector<double> jupiterClickBarMyClicks;
        std::vector<double> jupiterClickBarMyReleases;

        bool jupiterClickBarEnabled = true;
        float jupiterClickBarWindow = 2.f;

        // Video Mode -- a review/playback overlay, not a live-gameplay one.
        // No level needs to be open: the video plays full-screen, riding the
        // exact same scrub/loop/pause clock as the click bar
        // (jupiterClickBarPosSec), offset by jupiterVideoOffsetSec seconds so
        // "video timestamp" and "macro time zero" can be manually aligned.
        // Always plays the bundled JMF showcase video -- the "choose a
        // different video" picker was removed 2026-08-31 (Nigel: it crashed
        // on a single click, every time, "ditch the button" -- not a
        // double-click race like the earlier picker crash, something more
        // fundamentally broken about that specific flow) rather than chased
        // further, since the bundled video already covers the actual use
        // case with zero setup.
        bool jupiterVideoModeEnabled = false;
        float jupiterVideoOffsetSec = 0.f;
        float jupiterVideoOpacity = 0.6f;
        // Alignment tool, added 2026-08-31 (Nigel: "any easier way to fix
        // up the delay stuff, debug slider is tedious... heres a scroll bar
        // for the video, scroll until right at the first click"). When
        // active, the overlay (trainers/videomode.cpp) shows jupiterVideoAlignScrubSec
        // directly instead of the click bar's live clock, so the video can
        // be scrubbed by hand to find the exact moment of the macro's first
        // click; a button then sets jupiterVideoOffsetSec FROM that scrub
        // position automatically, replacing trial-and-error slider nudging.
        // Not persisted -- a one-shot alignment aid, not an ongoing
        // setting (jupiterVideoOffsetSec, the actual result, already is).
        bool jupiterVideoAlignToolActive = false;
        float jupiterVideoAlignScrubSec = 0.f;

        // The Trainer's own Video Mode (Nigel, 2026-10-18): a video you pick,
        // on the Trainer's click bar clock. One Video Mode runs at a time; the
        // Alignment Tool fields above serve whichever is on.
        bool trainerVideoModeEnabled = false;
        float trainerVideoOffsetSec = 0.f;
        float trainerVideoOpacity = 0.6f;
        std::string trainerVideoPath;  // UTF-8

        bool jupiterMusicEnabled = true;
        float jupiterMusicOffsetSec = 0.f;

        int jupiterAttemptCount = 0;
        float jupiterSessionBestPct = 0.f;
        std::vector<float> jupiterDeathPcts;

        bool jupiterLoopEnabled = false;
        int jupiterLoopStartIdx = -1;
        int jupiterLoopEndIdx = -1;

        bool jupiterGhostEnabled = true;
        bool jupiterBestGhostEnabled = false;
        bool jupiterScrubActive = false;
        float jupiterScrubPercent = 0.f;

        ClickIndicatorScore jupiterClickScore;

        TrainerMacroData trainerMacro;
        std::string trainerMacroName;
        std::string trainerMacroExt;  // the loaded file's extension (".brrr", ...)

        std::string trainerNotes;
        std::string trainerSegmentsRaw;

        bool trainerClickBarPaused = true;
        double trainerClickBarPosSec = 0.0;
        double trainerClickBarLastRealTime = 0.0;
        bool trainerClickBarLoop = false;
        bool trainerClickBarPageVisible = false;
        std::vector<double> trainerClickBarMyClicks;
        std::vector<double> trainerClickBarMyReleases;
        bool trainerClickBarEnabled = true;
        float trainerClickBarWindow = 2.f;

        bool trainerMusicEnabled = false;
        bool trainerMusicImported = false;
        float trainerMusicOffsetSec = 0.f;

        int trainerAttemptCount = 0;
        float trainerSessionBestPct = 0.f;
        std::vector<float> trainerDeathPcts;

        bool trainerLoopEnabled = false;
        int trainerLoopStartIdx = -1;
        int trainerLoopEndIdx = -1;

        bool trainerGhostEnabled = true;
        bool trainerBestGhostEnabled = false;
        bool trainerScrubActive = false;
        float trainerScrubPercent = 0.f;

        ClickIndicatorScore trainerClickScore;

        // Shared PERFECT/OK windows for both Jupiter and Trainer click
        // scoring, in milliseconds -- not frames, so they mean the same thing
        // regardless of the loaded macro's own TPS.
        float clickIndicatorPerfectMs = 20.f;
        float clickIndicatorOkMs = 60.f;
        // Click Indicators in the level (Bogdaner09's idea): the trainer macro's
        // coming presses drawn as bars where it pressed, as wide as it held.

        // The file `stem` + `ext` when `ext` is given; with a name alone, the
        // active theme's file first (findMacroFile). Saves the pick, name and
        // extension, for the next launch.
        bool loadTrainerMacro(const std::string& stem, const std::string& ext = "");
        // The JMF macro's ghost path: the bundled .gdr has inputs only, so the
        // JMF page hands over a played macro's path and this keeps it (memory
        // and a sidecar in the jupiter folder). Empty clears it.
        void setJupiterMacroPath(std::vector<MacroPathSample> const& samples);

        // Scores one real click (press or release) against `intervals`
        // (a macro's own press/release-time-pairs, in seconds) using
        // `score`'s nearest-unanswered matching. Updates `score`'s running
        // perfect/ok/miss tally and marks the match answered. Returns the
        // signed frame delta (negative = early) for display, or nullopt if
        // every interval of the requested kind is already answered (a real
        // miss with nothing left to compare against).
        // flag2 (one per interval, or null): in a 2-player level only the
        // intervals whose stored player flag is wantFlag2 can answer.
        std::optional<int> scoreRealClick(const std::vector<std::pair<double, double>>& intervals,
                                          ClickIndicatorScore& score,
                                          double clickTimeSec,
                                          bool isPress,
                                          double tps,
                                          const std::vector<uint8_t>* flag2 = nullptr,
                                          bool wantFlag2 = false);

        bool layoutMode = false;
        // GucciBot (2026-12-21): the open level was loaded with Layout mode on
        // (set as PlayLayer::init starts, never saved). Everything Layout mode
        // does asks this, not the switch: GD settles how an object looks while
        // the level loads, so the switch read live left half a layout when it
        // was flipped in an open level, and switching it off there took the
        // cheat mark off a level that was still a layout.
        bool layoutLevel = false;
        // Never in the editor: a flag changed on its objects would be saved
        // into the level.
        bool inLayoutLevel() const {
            return layoutLevel && !LevelEditorLayer::get();
        }
        bool noMirrorEffect = false;
        bool noMirrorRecordingOnly = false;
        bool rngLocked = false;
        bool protectedMode = false;

        // Nigel's ask (2026-09-13): the tier/shape/circle-skin system is
        // Juice's, and he doesn't use it. This is a hard override that makes
        // the overlay look like the frame-window counter in NaN's videos --
        // one plain ring per click, the fixed colour ramp below, and the
        // number to the LEFT of the ring rather than above it. When on it
        // ignores tiers, shapes, images and circle skin entirely; nothing
        // about those settings is lost, they just stop being consulted.
        bool fwDefaultLook = false;
        // Sub-option: the per-window bundled tier sounds (fw_1.wav ...
        // fw_9_12.wav, bundled in resources: FrameWindowSound looks in the
        // config folder, then resources, and main.cpp also copies them into
        // <save>/fw_assets for older saved bands) instead of GucciBot's own
        // "Brrr". Those are what this style normally uses;
        // the Brrr is a GucciBot thing, so it stays the default.
        bool fwDefaultLookBells = false;

        // The fixed ramp from NaN's overlay: hot = tight window, cool =
        // lenient. Shared by the markers and the legend so they can't drift
        // apart.
        static cocos2d::ccColor4F fwDefaultLookColor(int window) {
            if (window <= 1)
                return {1.00f, 0.27f, 0.27f, 1.f}; // red
            if (window == 2)
                return {1.00f, 0.60f, 0.20f, 1.f}; // orange
            if (window == 3)
                return {1.00f, 0.85f, 0.27f, 1.f}; // yellow
            if (window == 4)
                return {1.00f, 1.00f, 1.00f, 1.f}; // white
            if (window <= 6)
                return {0.40f, 0.87f, 0.53f, 1.f}; // green
            if (window <= 8)
                return {0.40f, 0.67f, 1.00f, 1.f}; // light blue
            return {0.36f, 0.42f, 0.93f, 1.f};     // blue
        }
        // Row labels for the legend, coarsest first (top of the list), so the
        // legend reads 9-10 / 7-8 / 5-6 / 4 / 3 / 2 / 1 exactly like NaN's.
        struct FwDefaultLookRow {
            int lo, hi;
        };
        static const std::vector<FwDefaultLookRow>& fwDefaultLookRows() {
            static const std::vector<FwDefaultLookRow> rows = {
                {9, 10}, {7, 8}, {5, 6}, {4, 4}, {3, 3}, {2, 2}, {1, 1}};
            return rows;
        }

        bool practiceRangeEnabled = false;
        struct FrameWindowMark {
            // Unknown until something measures where the click happened. A
            // mark created without a position -- a manual entry on a macro
            // with no recorded path -- used to carry whatever was on the
            // stack: the legend still counted it, but its ring landed off in
            // nowhere and never showed. See hasPosition().
            float x = std::numeric_limits<float>::quiet_NaN();
            float y = std::numeric_limits<float>::quiet_NaN();
            int window;
            bool player2;
            uint32_t frame;
            float percent;
            bool manual = false;
            bool isRelease = false;
            // (0,0) is also treated as missing: it is what a Calculate sample
            // keeps if the position capture never reached its frame, and no
            // real click happens at the level origin.
            bool hasPosition() const {
                return std::isfinite(x) && std::isfinite(y) && !(x == 0.f && y == 0.f);
            }
        };
        std::vector<FrameWindowMark> fwMarks;
        bool fwAnalyzing = false;
        bool fwProbeDied = false;
        float fwSavedMusicVolume = 0.f;
        float fwSavedEffectsVolume = 0.f;
        bool fwMusicMuted = false;
        // How many mutes hold the game silent right now: Calculate's own and
        // the Pathfinder's (Calculate's "Mute while it runs" switch was one
        // too, until it was removed on 2026-11-10). The volumes are saved
        // by the first and put back by the last, so two mutes in a row no
        // longer save the first one's zeros (test pass 2026-11-10, bug 1).
        int fwMuteHolds = 0;

        // Only the Classic Pathfinder still sets this (to Idle), and nothing
        // reads it: the states it had belonged to GucciBot's 1.x analyzer,
        // removed in 1.8.
        enum class FwState { Idle };
        FwState fwState = FwState::Idle;
        bool fwCkptCreatedThisFrame = false;
        void cancelAnalysis();
        void muteAnalysisMusic();
        void unmuteAnalysisMusic();
        bool holdMute();
        void releaseMute();
        // Writes the analyzer's results next to the current macro.
        void saveAcFrameWindowResults();
        // What a Calculate run that just stopped leaves next to the macro (the
        // menu calls it): a run that didn't finish keeps the windows saved
        // before it, and returns true when it did.
        bool saveAcResultsAfterRun(bool ok);
        // GucciBot (2026-11-15): while a Calculate run counts, its windows file
        // is written about every two minutes (the menu's frame calls this), and
        // once more when the game is closing (`closing`), so a game that
        // closes or a PC that shuts off mid-run loses two minutes at most.
        void keepRunningWindows(bool closing = false);
        // Drops the frame windows in memory (not the sidecar on disk) when
        // the macro they belong to stops being the loaded one.
        void forgetMacroWindows();
        // Set by forgetMacroWindows, cleared when the macro is loaded or saved
        // under the name in the name field. Until then the windows in memory
        // are not the windows of the file that name points at (it still names
        // the old macro), so they are kept in memory only.
        bool fwWindowsForgotten = false;
        // resume: Continue from where it stopped (FrameWindowAnalyzer::startResume),
        // every input without a window, keeping the windows already there.
        void analyzeFrameWindows(bool resume = false);
        // GucciBot (2026-12-27): the middle path (FrameWindowAnalyzer::startMiddle).
        // The menu saves the copy and counts it once it's found (ui/shell.cpp).
        // The macro is counted first if it isn't yet, and the path goes on from
        // there (middleNext, ui/shell.cpp).
        void findMiddlePath(bool counted = false);
        bool middleNext = false;

        // Calculate's last message for its page, shown under its buttons
        // while it isn't running: from a run starting, stopping or finishing,
        // or from Copy info. With fwAcOk false it shows as a warning.
        std::string fwAcReport;
        bool fwAcOk = false;

        // Other enabled mods that step physics or hook the same reset /
        // checkpoint path as the analyzer. Worked out again for every run and
        // whenever the input-mod pause changes (Click Between Frames only
        // counts while it's live; see analyzerConflicts() in engine_core.cpp
        // for why this matters).
        std::string fwAcConflicts;
        bool fwAcConflictsChecked = false;
        // Input mods paused while GucciBot records or plays (see
        // syncInputMods), for the Bot tab to say so. Empty when none are.
        std::string inputModsPaused;
        bool inputModsPausedState = false;
        bool inputModsSynced = false;
        void syncInputMods();
        const std::string& analyzerConflicts();

        bool autosaveAtLevelEnd = false;
        bool autosaveAtInterval = false;
        double autosaveIntervalSec = 60.0;
        bool replayBackupsEnabled = true;
        void applyIntervalAutosave();
        // An autosave (at the interval or the level's end): over the macro's
        // own file as always; when its file is another macro's (a fresh
        // recording under an old name), it can't ask, so it keeps both and
        // saves as "<name> 2" (the next free number), and the Name box
        // follows. Says so in a notification.
        void autosaveMacro();

        std::vector<std::string> storedMacros;
        std::set<std::string> incompatibleMacros;
        // Other bots' macros in the replays folder, and GucciBot 1.x's old
        // .brrr files, by file name: the Saved macros card converts them.
        std::vector<std::string> foreignMacros;
        // One (name, extension) per file, sorted: the Saved macros rows. One
        // name may be listed more than once, under several themes' extensions
        // (test pass 2026-11-10, bug 2: a map by name gave all of them one).
        std::vector<std::pair<std::string, std::string>> storedMacroFiles;
        std::unordered_set<std::string> jaMacros;
        std::unordered_set<std::string> giddeyMacros;
        std::unordered_set<std::string> toosiiMacros;
        std::unordered_set<std::string> bamMacros;
        std::unordered_set<std::string> sexyyMacros;
        std::unordered_set<std::string> juiceMacros;
        std::unordered_set<std::string> butlerMacros;
        std::unordered_set<std::string> saweetieMacros;
        std::unordered_set<std::string> maybachMacros;
        std::unordered_set<std::string> romoMacros;
        std::unordered_set<std::string> grizzleyMacros;
        std::unordered_set<std::string> redKingdomMacros;
        std::unordered_set<std::string> lemonadeMacros;
        std::unordered_set<std::string> brrrMacros;
        std::unordered_set<std::string> wakaMacros;
        std::unordered_set<std::string> youngstaMacros;
        std::unordered_set<std::string> knockerzMacros;
        std::unordered_set<std::string> rondoMacros;
        std::unordered_set<std::string> solarMacros;
        std::unordered_set<std::string> jupiterMacros;
        std::unordered_set<std::string> gbotMacros;
        std::unordered_map<std::string, std::unordered_set<std::string>> customThemeMacrosByExt;

        std::vector<BotSettingsPreset> settingsPresets;
        // False when it couldn't be saved (a name a file can't have, or the
        // file couldn't be written); the list only holds presets on disk.
        bool saveBotSettingsPreset(const std::string& name);
        bool loadBotSettingsPreset(const std::string& name);
        void deleteBotSettingsPreset(const std::string& name);

        // Macro Tools (ui/pages/macro_tools.cpp; the work is in
        // tools/macro_ops.*). They work on saved GBR6 macros by name and
        // never touch the loaded one. Trim and Merge write a new macro next
        // to the source (same folder and extension, "_trim" / "_merged",
        // numbered if taken) and reload the macro list; Outcome::message
        // says why when nothing was written.
        // With an extension, only that file (a Saved macros row names one).
        std::filesystem::path findMacroFile(const std::string& name, const std::string& ext = "") const;
        // Rename and/or re-extension a saved macro, sidecars included; empty on
        // success, else the reason (engine_core.cpp). fromExt picks which file
        // when one name is saved under several themes.
        std::string moveMacro(const std::string& from, const std::string& toName, const std::string& toExt = "",
                              const std::string& fromExt = "");
        struct MacroDiffResult {
            bool ok = false;
            std::string error;
            macroops::Diff diff;
        };
        // With an extension, that one file (one name can be saved under
        // several themes); without, findMacroFile's first match.
        MacroDiffResult diffMacros(const std::string& a, const std::string& b, int moveWindow,
                                   const std::string& extA = "", const std::string& extB = "");
        struct MacroToolResult {
            macroops::Outcome outcome;
            std::string savedAs;  // the new macro's name, when one was written
        };
        // `m` as a new macro "<stem><suffix>" (numbered if taken) in the folder
        // of `next_to`, which stays as it is.
        MacroToolResult saveMacroNextTo(macroops::Macro const& m, std::filesystem::path const& next_to,
                                        std::string const& stem, std::string const& suffix);
        MacroToolResult trimMacro(const std::string& name, int startTick, int endTick, bool rebase,
                                  const std::string& ext = "");
        // joinAt -1: B after A with the gap (macroops::merge). 0 and up: both
        // on their own frame numbers, B from that frame on (macroops::join).
        MacroToolResult mergeMacros(const std::string& a, const std::string& b, int gapTicks,
                                    const std::string& extA = "", const std::string& extB = "", int joinAt = -1);

        std::string startPosWarning;

        std::string loadedMacroLevelName;
        void recordTpsChange(double tps);
        // A run is going: not with no level open or no playtest on, the level
        // beaten, or the player dead with no checkpoint to go back to.
        bool runGoing() const;
        uint32_t rngSeedVal = 0;
        bool fastPlayback = false;

        float m_levelLength = 0.f;

        // In-game MCP server (src/mcp/). Off by default and loopback only --
        // it can drive the bot, so it stays something you switch on for a
        // debugging session, not something that is quietly listening.
        bool mcpEnabled = false;
        int mcpPort = 8790;

        void initialize();
        // The self-check initialize() ends with (Settings > Diagnostics);
        // again when the Disable bot switch puts GucciBot back in.
        void runSelfCheck();
        // The ONE place engine settings are read back from disk. Called from
        // initialize(), at startup, before anything can be played.
        //
        // Before 2026-09-26 there were two loaders: this one (reading
        // `updater_*`/`replay_*`/camelCase keys) and MenuInterface::
        // loadSettings() (reading `feat_*`/`eng_*`/snake_case keys), which only
        // ran when the menu was first opened. Nineteen fields -- TPS and Speed
        // among them -- were loaded from a DIFFERENT key by each. The keys this
        // side read are written by nothing at all, so every one of those
        // settings held a stale or default value from launch until the menu
        // happened to be opened, and then silently changed under you.
        //
        // Canonical key = the one that is actually written. Each field falls
        // back to its old key when the canonical one is absent, so nobody
        // loses a setting on the way across.
        void loadEngineSettings();
        void reloadMacroList();

        std::filesystem::path getReplayDir() const {
            return gucci::stdPath(Mod::get()->getSaveDir()) / "replays";
        }
        std::filesystem::path getPresetsDir() const {
            return gucci::stdPath(Mod::get()->getSaveDir()) / "presets";
        }

    private:
        GucciEngine() = default;
    };

    namespace gbpf {
        void renderAgencyDebug(PlayLayer* pl);
        void detachAgencyDebug();
    }

    // The macro path's nodes go (analysis/macropath.cpp): for an exit that
    // skips PlayLayer::onQuit (hooks/hook_edit_exit.cpp).
    namespace gbmp {
        void detachMacroPath();
    }

    namespace gbfw {
        void renderFrameWindows(PlayLayer* pl, bool isRecording);
        void playTierSound(int window);
        FMOD::ChannelGroup* frameWindowChannelGroup();
    } // namespace gbfw

    namespace gbpr {
        void renderPracticeRange(PlayLayer* pl);
        // For an exit that skips PlayLayer::onQuit (hooks/hook_edit_exit.cpp).
        void detachPracticeRange();
    }

} // namespace gucci
