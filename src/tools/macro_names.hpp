#pragma once

// GucciBot (2026-12-22): macros an older GucciBot saved under a garbled file
// name, put right once.
//
// Up to 2.0.2 a macro's name (the menu's text, so UTF-8) became a Windows
// file name through the PC's ANSI code page: an accented e, two bytes in
// UTF-8, was saved as the two letters those bytes are in that code page. The
// list read the name back the same wrong way, so it looked right in the menu
// and nowhere else. From 2.1 on a name is UTF-8 both ways
// (tools/path_text.hpp), and the list would show those files' garbled names.
//
// So once, before the macro list is first read, repairOnce() gives them the
// name they were meant to have. Nothing is ever replaced: a macro whose new
// name (or a side file's) is taken stays as it is, all of it, and the log
// says so.
//
// Windows only. Mac, Android and iOS never garbled a name: there these
// change nothing.
//
// No Geode in here: tools/run_macronames_tests.cpp tests it offline, with
// other PCs' code pages too.

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace gucci::macronames {

    // `codePage` everywhere below: 0 is this PC's own ANSI code page. The
    // tests give others.

    // The name a file was meant to have, when an older GucciBot garbled it
    // (`name`: a file's name or its stem, not a whole path). Nothing when it
    // isn't garbled: its bytes in the code page have to be UTF-8 with at
    // least one letter outside ASCII. One step only: a name garbled twice
    // comes back garbled once, which is what the old list showed.
    //
    // On Chinese, Japanese and Korean Windows a name that's right can pass
    // that by chance when it's a letter or two long (the Chinese word for
    // "mode" is, byte for byte, two odd Latin letters). What people type
    // there is three bytes a letter, so on those code pages a reading with
    // nothing longer than two bytes doesn't count.
    //
    // On Thai Windows too: one in 70 words of a Thai dictionary does, one in
    // 12 of the two-letter ones (the word for "car" is, byte for byte, an o
    // with two dots). There a reading counts when it has a Thai letter in it,
    // or when the name as it stands has a control character (U+0080 to
    // U+009F), which no right name does. What that costs: a name with only a
    // few accented letters ("cafe" with its accent), typed on a Thai PC, can't
    // be told from a right one and stays garbled.
    std::optional<std::filesystem::path> ungarbled(std::filesystem::path const& name, unsigned codePage = 0);

    // What to call a macro that comes in as a file from somewhere else: its
    // file's own name (`part`: the stem), or the one it was meant to have
    // when GucciBot 2.0 wrote the file on a PC like this one.
    std::string nameOf(std::filesystem::path const& part);

    // A macro's name as an older GucciBot saved it (a setting, a queue, a
    // macro's own header), as it's spelled now. A file whose name was right
    // had it saved in the ANSI code page, which isn't UTF-8 unless it's plain
    // ASCII; a garbled one's was UTF-8 already.
    std::string fromSaved(std::string_view saved, unsigned codePage = 0);

    // The other way round: what an older GucciBot called the macro that is
    // `name` now, for what is saved under a macro's name. Nothing when it was
    // the same.
    std::optional<std::string> oldSpelling(std::string_view name, unsigned codePage = 0);

    struct RepairOptions {
        unsigned codePage = 0;
        std::function<void(std::string const&)> log;  // one line for each macro renamed or left alone
        int dieAfter = -1;  // tests: stop dead after this many renames, as if the game had closed
    };

    struct RepairResult {
        bool ran = false;   // there was something to look at (false: done on an earlier launch)
        int renamed = 0;    // macros (each with everything that belongs to it)
        int left = 0;       // left alone: a name it needs is taken
        int waiting = 0;    // couldn't be renamed now (a file in use): the next launch tries again
        bool died = false;  // tests: dieAfter was reached
    };

    // `replays` is the macros' folder; `note` the text file that remembers
    // this was done. The whole plan is written there before the first file
    // moves, so a launch that dies in between is finished by the next one,
    // from that plan and not from the names it finds: a name garbled twice
    // loses one layer, however often the game dies.
    RepairResult repairOnce(std::filesystem::path const& replays, std::filesystem::path const& note,
                            RepairOptions const& options);

} // namespace gucci::macronames
