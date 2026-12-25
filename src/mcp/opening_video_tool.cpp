// gucci_opening_video: the opening video (ui/opening_video.hpp) for a test
// launch started with GUCCIBOT_OPENING_VIDEO=1. What it's doing, what came of
// the last one, and the three things a test can't do by hand: play it, skip it
// as a key would, and forget it (as if the game had never opened with it).

#include "mcp_server.hpp"

#include "hacks/safemode.hpp"
#include "ui/opening_video.hpp"

#include <Geode/Geode.hpp>

#include <string>

using namespace geode::prelude;

namespace gucci::mcp {

    void registerOpeningVideoTools(Server& server) {
        auto props = matjson::Value::object();
        auto action = matjson::Value::object();
        action["type"] = "string";
        action["description"] = "watch (as Watch it again), skip (as a key would), forget (a first launch again); "
                                "none: only the state";
        props["do"] = action;
        auto schema = matjson::Value::object();
        schema["type"] = "object";
        schema["properties"] = props;

        server.addTool({
            "gucci_opening_video",
            "The opening video, test launches only: playing, phase, seconds (the video's clock), sound_seconds, "
            "pictures (shown so far), worst_off_ms (a picture's furthest from the sound), longest_still_ms, "
            "menu_music_paused, last (how the last one ended), on (the switch), asking (the switch is the first thing "
            "in the menu now) and the saved flags.",
            schema,
            [](matjson::Value const& a) -> matjson::Value {
                if (!gucci::safemode::testLaunch())
                    throw ToolError("test launches only (tools/assist.py launch)");
                auto const what = a["do"].asString().unwrapOr("");
                if (what == "watch")
                    openingvideo::watchAgain();
                else if (what == "skip")
                    openingvideo::skip("the test tool");
                else if (what == "forget")
                    openingvideo::forget();
                else if (!what.empty())
                    throw ToolError("do is watch, skip or forget");
                return openingvideo::state();
            },
        });
    }

} // namespace gucci::mcp
