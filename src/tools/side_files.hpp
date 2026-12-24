#pragma once

// GucciBot (2026-12-22): the files in replays/sidecars that go with a macro:
// run.brrr has run.brrr.fwac, run.brrr.path, run.brrr.bak.fwac...
//
// Which ones is the folder's to say. To Windows "run" and "Run" are one name:
// a macro saved as "run" and saved over as "Run" keeps its file run.brrr, and
// Calculate then writes Run.brrr.fwac. Compared letter by letter that one
// isn't run.brrr's, so Rename left the frame windows under the old name. Where
// capitals do count they are two macros, and each keeps its own files.
//
// No Geode in here: tools/run_macronames_tests.cpp tests it offline.

#include "tools/path_text.hpp"

#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace gucci::sidefiles {

    struct SideFile {
        std::filesystem::path path;
        std::filesystem::path::string_type rest;  // what comes after the macro's file name: ".fwac"
    };

    // Those of the macro file `macro`, which doesn't have to be there any
    // more. `macroExts`: the extensions a macro's file can have, so one that
    // is called "run.brrr.copy" keeps its files from the macro "run".
    inline std::vector<SideFile> of(std::filesystem::path const& macro, std::vector<std::string> const& macroExts) {
        namespace fs = std::filesystem;
        using Text = fs::path::string_type;
        auto const dot = static_cast<Text::value_type>('.');
        Text const file = macro.filename().native();
        auto const folder = macro.parent_path() / "sidecars";

        auto const anotherMacro = [&](Text const& name) {
            std::error_code ec;
            return std::find(macroExts.begin(), macroExts.end(), pathToString(fs::path(name).extension())) !=
                       macroExts.end() &&
                   fs::is_regular_file(macro.parent_path() / name, ec);
        };

        std::vector<SideFile> out;
        std::error_code ec;
        for (fs::directory_iterator walk(folder, ec), end; !ec && walk != end; walk.increment(ec)) {
            std::error_code typeEc;
            if (!walk->is_regular_file(typeEc))
                continue;
            Text const name = walk->path().filename().native();
            bool ours = false;
            Text rest;
            for (auto at = name.find(dot, 1); at != Text::npos; at = name.find(dot, at + 1)) {
                if (ours) {
                    if (anotherMacro(name.substr(0, at))) {
                        ours = false;
                        break;
                    }
                    continue;
                }
                rest = name.substr(at);
                // Another spelling: is it the same file to this folder?
                std::error_code sameEc;
                ours = name.compare(0, at, file) == 0 || fs::equivalent(folder / (file + rest), walk->path(), sameEc);
            }
            if (ours)
                out.push_back({walk->path(), rest});
        }
        return out;
    }

} // namespace gucci::sidefiles
