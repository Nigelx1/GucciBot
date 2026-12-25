// gucci_opening_video: the opening video (ui/opening_video.hpp) for a test
// launch started with GUCCIBOT_OPENING_VIDEO=1. What it's doing, what came of
// the last one, and the things a test can't do by hand: play it, skip it as a
// key would, press the mouse (the loader reads it as raw input, so a window
// message is no click), and forget it (as if the game had never opened with it).

#include "mcp_server.hpp"

#include "hacks/safemode.hpp"
#include "ui/opening_video.hpp"

#include <Geode/Geode.hpp>
#include <Geode/utils/Keyboard.hpp>

#include <string>

using namespace geode::prelude;

namespace gucci::mcp {

    void registerOpeningVideoTools(Server& server) {
        auto props = matjson::Value::object();
        auto action = matjson::Value::object();
        action["type"] = "string";
        action["description"] = "watch (as Watch it again), skip (as a key would), click (the loader's left press and "
                                "release: press_taken, release_taken), forget (a first launch again); none: only the "
                                "state";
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
                else if (what == "click") {
                    // As the loader does it: what a listener stops never becomes
                    // a touch.
                    using D = MouseInputData;
                    auto const taken = [](D::Action action) {
                        D data(D::Button::Left, action, 0.0, KeyboardModifier::None);
                        return MouseInputEvent().send(data) == ListenerResult::Stop;
                    };
                    bool const press = taken(D::Action::Press);
                    bool const release = taken(D::Action::Release);
                    auto out = openingvideo::state();
                    out["press_taken"] = press;
                    out["release_taken"] = release;
                    return out;
                } else if (!what.empty())
                    throw ToolError("do is watch, skip, click or forget");
                return openingvideo::state();
            },
        });
    }

} // namespace gucci::mcp
