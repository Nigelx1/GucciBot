#pragma once

// The AI a run starts from: "AI base" on the Pathfinder page, with Import and
// Export (Nigel's ideas, 2026-12-25). An AI is one .gbnn file (ai/net.hpp).
//
// The built-in one unless another is picked. Until then a pilot.gbnn in
// AI_ROOT\weights always won, without a word: one our November training had
// left there kept Nigel's runs at 14% on a level the built-in one finishes.
// And a level's self-trained network was used on its own, whenever it had been
// trained from the pilot in use; now it's in the list too.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace gucci::ai::base {

    struct Entry {
        std::string id;              // "": the built-in one, "level", "own", or "import/<file name>"
        std::string name;            // as the list shows it
        std::string detail;          // when it was trained, or where it's from
        std::filesystem::path file;  // empty: the built-in one
    };

    // What can be picked with this level open, the built-in one first.
    std::vector<Entry> const& entries();
    // The one picked: the built-in one when nothing is, or when it isn't there
    // (a level without a self-trained one, a file that was deleted).
    Entry picked();
    // What's picked, there or not.
    std::string pickedId();
    void pick(std::string const& id);
    // The files changed: look again (self-training saved one, a run starts).
    void changed();

    struct Result {
        bool ok = false;
        std::string text;            // one line for the page
        std::filesystem::path file;  // the copy that was made
    };
    // Checks an AI someone shared, keeps a copy and picks it.
    Result importFile(std::filesystem::path const& file);
    // Copies the picked one out, as a file to send.
    Result exportPicked();
    // Deletes the one kept in this file, for good (Nigel, 2026-12-25: "how do u
    // delete an ai base").
    Result remove(std::filesystem::path const& file);
    // One for the middle of a sentence: its name, or "this level's self-trained AI".
    std::string called(Entry const& e);

    std::filesystem::path importedDir();
    std::filesystem::path exportedDir();

} // namespace gucci::ai::base
