#pragma once

// GucciBot (2026-12-22): the preset files in a folder, by the name the menu
// shows: the engine's presets and the render presets.
//
// A name is UTF-8 both ways (path_text.hpp). It was path::string(), which
// closed the game when the Render page opened on a preset file whose name the
// PC's code page can't spell: a Japanese one, put in the folder by hand, on an
// English Windows.
//
// Up to 2.0.2 a preset named with an accent was saved under a garbled file
// name. That file stays as it is and goes on under the name it was given: it's
// listed, loaded, saved over and deleted by it (macro_names.hpp has the rule).
//
// No Geode in here: tools/run_macronames_tests.cpp tests it offline.

#include "tools/macro_names.hpp"
#include "tools/path_text.hpp"

#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace gucci::presetfiles {

    struct Preset {
        std::string name;
        std::filesystem::path file;
    };

    // Every preset in `dir`, in the folder's own order.
    inline std::vector<Preset> in(std::filesystem::path const& dir) {
        std::vector<Preset> out;
        std::error_code ec;
        for (std::filesystem::directory_iterator walk(dir, ec), end; !ec && walk != end; walk.increment(ec)) {
            std::error_code typeEc;
            if (walk->is_regular_file(typeEc) && walk->path().extension() == ".json")
                out.push_back({macronames::nameOf(walk->path().stem()), walk->path()});
        }
        return out;
    }

    // The file of the preset called `name`: the one there is, or where a new
    // one goes.
    inline std::filesystem::path fileOf(std::filesystem::path const& dir, std::string const& name) {
        auto const own = dir / pathFromUtf8(name + ".json");
        std::error_code ec;
        if (!std::filesystem::exists(own, ec))
            for (auto const& p : in(dir))
                if (p.name == name)
                    return p.file;
        return own;
    }

} // namespace gucci::presetfiles
