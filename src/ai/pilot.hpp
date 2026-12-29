#pragma once

// The AI pilot plays and practices (stage D of the AI pilot build,
// 2026-11-02). Trained networks (src/ai/net.*) decide every tick from what
// the pilot sees (src/ai/observe.*), in the AI's own session of GD's physics
// (src/ai/sim.hpp). Nothing here calls the old search.
//
// How it practices (DESIGN.md, "How it practices"): play from the level's
// start with the pilot; on a death, name what killed it, pick the decision
// that was most likely the mistake (the critic's advantage when a critic is
// loaded, else the pilot's least-sure decisions near its last presses and
// releases, most recent first), change it, go back to a saved state from
// just before it and let the pilot carry on. A change that gets further is
// kept; the same death again tries the next mistake; when no change near a
// death gets past it, the changes get longer and reach further back, and
// last of all it goes back to the death before. Every death gets a plain
// sentence. A completed run is saved as a GucciBot macro and played in the
// real game (absense::judge) to confirm it.

#include "ai/job.hpp"
#include "ai/net.hpp"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <string>

#include <matjson.hpp>

namespace gucci::ai::pilot {

    // <AI_ROOT>\weights (the trainer's exports go there), or the folder in
    // GUCCIBOT_AI_WEIGHTS, or the one given to setWeightsDir (gucci_ai_reload
    // dir): several games, each with its own pilot (2026-11-03). A relative
    // folder is under AI_ROOT.
    std::filesystem::path weightsDir();
    // For the rest of this launch; empty goes back to the default above.
    void setWeightsDir(std::string const& dir);
    // One was given (either way): its networks are used before anything else.
    bool weightsDirGiven();

    // Loads the pilot picked as the AI base (ai/base.hpp), the copy shipped
    // with the mod by default (resources/ai, since 2026-11-19). From a folder
    // that was given (above), or for the user's own pilot.gbnn, the folder's
    // critic.gbnn and reader.gbnn too. (Until 2026-12-25 weightsDir()'s files
    // always came first.) A network trained for another layout is refused with
    // a message saying which. Returns {models: [...] (each with built_in),
    // pilot_loaded, critic_loaded, reader_loaded, obs_layout_hash,
    // tape_layout_hash, weights_dir}.
    matjson::Value reload();
    // The pilot is loaded (loads on first ask, and when the AI base changed).
    bool ready();
    // Why this network can't be a pilot ("": it can): a dense one with the
    // inputs a pilot sees and a hold_logit output, or (2026-12-28) the odds
    // of keep, flip0, flip1, ... for the next few ticks (ai/window.hpp).
    std::string pilotProblem(net::Net const& n);
    // One plain line for the menu: which pilot is loaded (the built-in one or
    // the user's own), or why none is.
    std::string weightsLine();
    // The loaded pilot for the other AI jobs (the rollout), or null; its
    // hold_logit output and the file it came from. window: how many ticks it
    // decides at once (0: one at a time, by hold_logit).
    net::Net* pilotNet(int& holdIndex, std::string& path, int* window = nullptr);

    struct PlayOptions {
        int maxAttempts = 50000;  // a few thousand a second on easy levels
        double maxSeconds = 300.0;
        std::string saveMacro;      // empty: "AI - <level name>"
        bool logPractice = false;   // write practice logs (AI contract v2 section 6)
        bool logLine = false;       // write the furthest line to AI_ROOT\lines, to learn from
        // A pilot that decides several ticks at once: how much its odds for a change have to add
        // up to before it changes (0: its best guess, tick by tick), and over how long they count.
        double steady = 0.0, steadyMs = 100.0;
        int seed = 0;  // Practice for such a pilot: other draws, so another run of tries
        // Clicking like a person (tools/click_rules.hpp): the most clicks in any one second, and the
        // shortest press or pause in ms. 0: no such rule.
        int clicksPerSecond = 0;
        double shortestClickMs = 0.0;
        double sliceMs = 0.0;  // work per frame while it runs (0: as it is)
        bool judge = true;          // confirm a completed run in the real game
        // The hand-written practice rules (2026-11-03): the Pathfinder page's
        // Practice switch, on by default there since 2026-11-19 (practiceOn,
        // below). False here, so gucci_ai_play without `practice` still plays
        // the network alone. Off: its first attempt is its own best guess
        // (greedy); later attempts start from the level's start again and
        // sample from its own odds at `temperature`.
        bool practice = false;
        double temperature = 1.0;
        // Self-training (2026-11-19), with the network alone: each time a
        // sampled run gets further (a block past the last time it trained, up
        // to a quarter second before the death, while learning has taken at
        // most half the playing time), the pilot trains on what that run did
        // (up to 60 passes, in the job's slices); the next attempt plays the trained
        // network's best guess, and the trained network is kept, and saved for
        // the level (weightsDir()/levels/<level id>.gbnn), only if that gets
        // further than the kept one's did. A finished sampled run is learned
        // until every decision of it is the network's own. Off with Practice
        // (its line replays the network's decisions).
        bool selfTrain = true;
        // Play with the level's own trained network when there is one (from
        // the same pilot), before pilot.gbnn and the built-in one.
        bool levelNet = true;
        // A run that stops without beating the level (stuck, out of attempts
        // or time, stopped, the level left) saves its furthest attempt as a
        // macro, "AI - <level name> furthest", numbered past one already
        // there (Juice's ask, 2026-11-22). On for the Pathfinder page's
        // Start; gucci_ai_play asks for it (save_furthest), so test runs don't
        // fill the replays folder.
        bool saveFurthest = true;
    };
    // Where a level's trained network is kept.
    std::filesystem::path levelNetPath(int64_t levelId);
    // Plays the open level. Null with `why` when it can't start.
    std::unique_ptr<job::Job> makePlay(PlayOptions const& options, std::string& why);

    // For the menu: the play job running now (0: none), and the newest lines
    // it wrote (death sentences, the outcome).
    struct Live {
        int job = 0;
        float bestPercent = 0.0f;
        int attempts = 0;
        std::deque<std::string> lines;  // newest last, at most 8
        // The macro this run was saved as ("": none yet), for the page's Load
        // button: among the lines it was easy to miss (DenisGMD, 2026-12-25).
        std::string savedAs;
        std::string savedExt;
        bool savedFinished = false;  // the whole level, not the furthest run
    };
    Live const& live();
    void setLiveJob(int id);

    // The Pathfinder page's engine: the AI or the search (the default).
    bool engineAi();
    void setEngineAi(bool on);

    // The AI card's Practice switch (saved under pf_ai_practice; on by
    // default since 2026-11-19, build -h). Self-training runs only with it
    // off, when the network plays alone.
    bool practiceOn();
    void setPracticeOn(bool on);

} // namespace gucci::ai::pilot
