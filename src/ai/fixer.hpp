#pragma once

// GucciBot (2026-12-29): a macro that dies on the way, made to get through by
// moving a few of its clicks by a tick or two (tools/macro_fix.hpp has the
// changes it tries). The tries run in the simulated copies of the player, from
// just before each change; what gets through there is played in the real game
// before it's saved, as a new macro next to the one it started from.

#include "ai/job.hpp"

#include <memory>
#include <string>

namespace gucci::ai {

    struct FixOptions {
        std::string name, ext;  // a saved macro and the extension it's saved under
        double maxSeconds = 60.0;
    };
    // For the level that's open. Null with `why` when it can't: no level, a
    // platformer or a two-player one, another run, or something in the macro
    // the simulation doesn't play. The job's result: {text, good, fixed,
    // saved, from_percent, to_percent, tries, seconds, ...}.
    std::unique_ptr<job::Job> makeFix(FixOptions const& options, std::string& why);

} // namespace gucci::ai
