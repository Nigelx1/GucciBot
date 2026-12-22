#include "tools/macro_names.hpp"

#include "tools/path_text.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <exception>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <system_error>
#include <utility>
#include <vector>
#endif

namespace gucci::macronames {

    namespace fs = std::filesystem;

#if defined(_WIN32)

    namespace {

        unsigned pageOf(unsigned codePage) {
            return codePage ? codePage : GetACP();
        }

        // A name's bytes in the code page: what path::string() gave the older
        // builds, so what they called the macro. Nothing when the code page
        // doesn't have all of its letters (path::string() threw for it).
        std::optional<std::string> inCodePage(std::wstring_view name, unsigned page) {
            // On a PC set to UTF-8 (Windows' own switch for it) nothing was
            // ever garbled, and Windows refuses the last argument below.
            if (name.empty() || page == CP_UTF8)
                return std::nullopt;
            BOOL missing = FALSE;
            int const n = WideCharToMultiByte(page, WC_NO_BEST_FIT_CHARS, name.data(), static_cast<int>(name.size()),
                                              nullptr, 0, nullptr, &missing);
            if (n <= 0 || missing)
                return std::nullopt;
            std::string out(static_cast<std::size_t>(n), '\0');
            if (WideCharToMultiByte(page, WC_NO_BEST_FIT_CHARS, name.data(), static_cast<int>(name.size()), out.data(),
                                    n, nullptr, &missing) != n ||
                missing)
                return std::nullopt;
            return out;
        }

        // Text in the code page, as the older builds' paths read it. A byte
        // that isn't a letter there becomes that code page's stand-in.
        std::wstring fromCodePage(std::string_view text, unsigned page) {
            if (text.empty())
                return {};
            int const n = MultiByteToWideChar(page, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            if (n <= 0)
                return detail::widen(text);
            std::wstring out(static_cast<std::size_t>(n), L'\0');
            MultiByteToWideChar(page, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
            return out;
        }

        // ---- the one-time rename

        using Name = std::wstring;  // a file, from the replays folder: "x.brrr", "sidecars\\x.brrr.fwac"

        struct Move {
            Name from, to;
        };

        enum class Fate { ToDo, Renamed, Left };

        // A macro and everything that belongs to it: all of it moves, or
        // none of it. The macro's own file is the first.
        struct Group {
            Fate fate = Fate::ToDo;
            std::vector<Move> files;
        };

        bool there(fs::path const& p) {
            std::error_code ec;
            // A file Windows won't say anything about counts as there: a name
            // is only free when it's known to be.
            return fs::symlink_status(p, ec).type() != fs::file_type::not_found;
        }

        // The names of the files right in `dir`, sorted. Nothing when the
        // folder is there but can't be read to its end.
        std::optional<std::vector<Name>> filesIn(fs::path const& dir) {
            std::vector<Name> out;
            if (!there(dir))
                return out;
            std::error_code ec;
            for (fs::directory_iterator walk(dir, ec), end; !ec && walk != end; walk.increment(ec)) {
                std::error_code typeEc;
                if (walk->is_regular_file(typeEc))
                    out.push_back(walk->path().filename().native());
            }
            if (ec)
                return std::nullopt;
            std::sort(out.begin(), out.end());
            return out;
        }

        // Names in the order Windows' folders have them, where capitals don't
        // count.
        struct AsWindows {
            bool operator()(Name const& a, Name const& b) const {
                return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()),
                                            TRUE) == CSTR_LESS_THAN;
            }
        };
        using Names = std::set<Name, AsWindows>;

        // The macro `file` belongs to: x.brrr has x.brrr.bak, x.brrr.1x and
        // the sidecars x.brrr.fwac, x.brrr.bak.fwac... (engine_core.cpp's
        // backupExisting and sidecarPath). Itself when it's nobody's; nothing
        // when it isn't in `files` either.
        //
        // GucciBot (2026-12-22): spelled as in `files`, whatever `file`'s
        // capitals are. 2.0 left side files with others than their macro's (a
        // macro "run" saved over as "Run" kept its name, and Calculate wrote
        // "Run"'s windows), and found them, because to Windows it's one name.
        std::optional<Name> ownerIn(Names const& files, Name const& file) {
            for (auto dot = file.find(L'.', 1); dot != Name::npos; dot = file.find(L'.', dot + 1))
                if (auto const owner = files.find(file.substr(0, dot)); owner != files.end())
                    return *owner;
            auto const self = files.find(file);
            return self != files.end() ? std::optional(*self) : std::nullopt;
        }

        // What has to move. No list of extensions: a custom theme's isn't
        // known this early in a launch. A sidecar whose macro is gone stays
        // as it is: nothing reads it, and under its right name it could end
        // up on another macro. Nothing when a folder can't be read.
        std::optional<std::vector<Group>> planFor(fs::path const& replays, unsigned page) {
            auto const macros = filesIn(replays);
            auto const sidecars = filesIn(replays / L"sidecars");
            auto const exports = filesIn(replays / L"exports");
            if (!macros || !sidecars || !exports)
                return std::nullopt;

            std::vector<Group> plan;
            Names const all(macros->begin(), macros->end());
            std::map<Name, std::size_t> groupOf;  // a garbled macro's file -> its place in `plan`
            for (auto const& file : *macros) {
                if (ownerIn(all, file) != file)
                    continue;
                if (auto const meant = ungarbled(file, page)) {
                    groupOf[file] = plan.size();
                    plan.push_back({Fate::ToDo, {{file, meant->native()}}});
                }
            }
            auto const with = [&](std::vector<Name> const& files, Name const& folder) {
                for (auto const& file : files) {
                    auto const owner = ownerIn(all, file);
                    auto const at = owner && *owner != file ? groupOf.find(*owner) : groupOf.end();
                    if (at == groupOf.end())
                        continue;
                    auto& group = plan[at->second];
                    group.files.push_back({folder + file, folder + group.files.front().to + file.substr(owner->size())});
                }
            };
            with(*macros, L"");
            with(*sidecars, L"sidecars\\");
            // What was exported to another bot's format: one file each.
            for (auto const& file : *exports)
                if (auto const meant = ungarbled(file, page))
                    plan.push_back({Fate::ToDo, {{L"exports\\" + file, L"exports\\" + meant->native()}}});
            return plan;
        }

        // ---- the note: what is to be renamed, then what was

        constexpr std::string_view kNoteHead = "GBNAMES\t1";
        constexpr std::string_view kNoteWhat =
            "# Macros an older version saved under a garbled file name (accents, Cyrillic, Japanese...), renamed once.\n"
            "# Keep this file: without it they are looked for again at the next launch.";

        std::string_view word(Fate f) {
            return f == Fate::Renamed ? "renamed" : f == Fate::Left ? "left" : "macro";
        }

        bool writeNote(fs::path const& note, std::vector<Group> const& plan, bool done) {
            std::string text(kNoteHead);
            text += "\n" + std::string(kNoteWhat) + "\nstate\t" + (done ? "done" : "working") + "\n";
            for (auto const& g : plan)
                for (std::size_t i = 0; i < g.files.size(); ++i) {
                    if (i > 0 && g.fate != Fate::ToDo)
                        break;  // of what's over, the macro's own line is enough
                    text += std::string(i == 0 ? word(g.fate) : "with") + "\t" + detail::narrow(g.files[i].from) + "\t" +
                            detail::narrow(g.files[i].to) + "\n";
                }
            text += "end\n";
            // Written aside and moved into place, so the note is never half a
            // plan.
            auto tmp = note;
            tmp += L".tmp";
            {
                std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
                f.write(text.data(), static_cast<std::streamsize>(text.size()));
                f.close();
                if (!f)
                    return false;
            }
            return MoveFileExW(tmp.c_str(), note.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        }

        struct Note {
            bool done = false;
            std::vector<Group> plan;
        };

        // Nothing when there's no note, or it isn't a whole one: then the
        // folder is looked through again.
        std::optional<Note> readNote(fs::path const& path) {
            std::ifstream f(path, std::ios::binary);
            if (!f)
                return std::nullopt;
            std::string const text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            Note note;
            bool head = false, state = false, end = false;
            for (std::size_t at = 0; at < text.size();) {
                auto const stop = std::min(text.find('\n', at), text.size());
                std::string line = text.substr(at, stop - at);
                at = stop + 1;
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                if (!head) {
                    if (line != kNoteHead)
                        return std::nullopt;
                    head = true;
                    continue;
                }
                if (line == "end")
                    end = true;
                auto const tab = line.find('\t');
                if (line.empty() || line[0] == '#' || tab == std::string::npos)
                    continue;
                std::string const what = line.substr(0, tab), rest = line.substr(tab + 1);
                if (what == "state") {
                    state = true;
                    note.done = rest == "done";
                    continue;
                }
                auto const second = rest.find('\t');
                if (second == std::string::npos)
                    return std::nullopt;
                Move move{detail::widen(rest.substr(0, second)), detail::widen(rest.substr(second + 1))};
                if (what == "with" && !note.plan.empty())
                    note.plan.back().files.push_back(std::move(move));
                else if (what == "macro" || what == "renamed" || what == "left")
                    note.plan.push_back({what == "macro"     ? Fate::ToDo
                                         : what == "renamed" ? Fate::Renamed
                                                             : Fate::Left,
                                         {std::move(move)}});
                else
                    return std::nullopt;
            }
            if (!state || !end)
                return std::nullopt;
            return note;
        }

        RepairResult repair(fs::path const& replays, fs::path const& notePath, RepairOptions const& options) {
            RepairResult result;
            unsigned const page = pageOf(options.codePage);
            // Nothing to look for on a PC set to UTF-8. No note either: turned
            // off again, the macros from before are found then.
            if (page == CP_UTF8)
                return result;
            auto const say = [&](std::string const& line) {
                if (options.log)
                    options.log(line);
            };

            std::vector<Group> plan;
            if (auto note = readNote(notePath)) {
                if (note->done)
                    return result;
                plan = std::move(note->plan);
                say("Macro names: finishing the renames the last launch didn't get to");
            } else {
                auto found = planFor(replays, page);
                if (!found) {
                    say("Macro names: the replays folder couldn't be read; the next launch tries again");
                    return result;
                }
                plan = std::move(*found);
                // Without the plan on disk nothing moves (see the header).
                if (!writeNote(notePath, plan, plan.empty())) {
                    say("Macro names: " + pathToString(notePath.filename()) +
                        " couldn't be written, so nothing was renamed; the next launch tries again");
                    return result;
                }
                if (plan.empty())
                    return result;
            }
            result.ran = true;

            int moves = 0;
            for (auto& g : plan) {
                if (g.fate != Fate::ToDo || g.files.empty())
                    continue;
                auto const from = detail::narrow(g.files.front().from), to = detail::narrow(g.files.front().to);
                // Where each file is now. Gone from its old name: a launch
                // that died had moved it already.
                std::vector<Move const*> moving;
                std::string taken;
                for (auto const& m : g.files) {
                    if (!there(replays / m.from))
                        continue;
                    moving.push_back(&m);
                    if (taken.empty() && there(replays / m.to))
                        taken = detail::narrow(m.to);
                }
                // A file on its own here (x.brrr.bak, its macro deleted) isn't
                // given to another macro that has the name: x.brrr's next
                // backup would replace it. An export has no side files, so
                // there x.gdr.json beside x.gdr is one more export.
                auto const& name = g.files.front().to;
                bool const isExport = name.find(L'\\') != Name::npos;
                for (auto dot = name.find(L'.', 1); !isExport && taken.empty() && dot != Name::npos;
                     dot = name.find(L'.', dot + 1)) {
                    std::error_code ec;
                    if (fs::is_regular_file(replays / name.substr(0, dot), ec))
                        taken = detail::narrow(name.substr(0, dot));
                }

                std::vector<Move const*> moved;
                std::string trouble;
                // The macro's own file last, so it only gets its name once
                // everything of its is there.
                std::reverse(moving.begin(), moving.end());
                for (auto const* m : moving) {
                    if (!taken.empty())
                        break;
                    if (moves == options.dieAfter) {
                        result.died = true;
                        return result;
                    }
                    // MoveFileW never replaces a file (fs::rename does).
                    if (MoveFileW((replays / m->from).c_str(), (replays / m->to).c_str())) {
                        ++moves;
                        moved.push_back(m);
                        continue;
                    }
                    auto const why = GetLastError();
                    if (why == ERROR_ALREADY_EXISTS || why == ERROR_FILE_EXISTS)
                        taken = detail::narrow(m->to);
                    else
                        trouble = std::system_category().message(static_cast<int>(why));
                    for (auto const* back : moved)
                        MoveFileW((replays / back->to).c_str(), (replays / back->from).c_str());
                    break;
                }
                if (!taken.empty()) {
                    g.fate = Fate::Left;
                    ++result.left;
                    say("Macro names: \"" + from + "\" stays as it is: it would be \"" + to + "\", and \"" + taken +
                        "\" is there already");
                } else if (!trouble.empty()) {
                    ++result.waiting;
                    say("Macro names: \"" + from + "\" couldn't be renamed to \"" + to + "\" (" + trouble +
                        "); the next launch tries again");
                } else {
                    g.fate = Fate::Renamed;
                    ++result.renamed;
                    auto const more = g.files.size() - 1;
                    say("Macro names: \"" + from + "\" is \"" + to + "\" now" +
                        (more == 0   ? std::string()
                         : more == 1 ? ", and the file that goes with it"
                                     : ", and the " + std::to_string(more) + " files that go with it"));
                }
            }
            if (!writeNote(notePath, plan, result.waiting == 0))
                say("Macro names: " + pathToString(notePath.filename()) + " couldn't be updated");
            return result;
        }

    } // namespace

    std::optional<fs::path> ungarbled(fs::path const& name, unsigned codePage) {
        unsigned const page = pageOf(codePage);
        auto const bytes = inCodePage(name.native(), page);
        if (!bytes)
            return std::nullopt;
        std::size_t longest = 1;  // the most bytes any letter takes
        bool thai = false;        // a Thai letter is among them
        for (std::size_t i = 0; i < bytes->size();) {
            std::uint32_t letter = 0;
            auto const n = utf8::decode(*bytes, i, letter);
            // On those same PCs half of a letter can be a \ or a |, and no
            // macro was ever named with one.
            if (n == 0 || letter < 0x20 || (letter < 0x80 && std::strchr("\\/:*?\"<>|", static_cast<int>(letter))))
                return std::nullopt;
            longest = std::max(longest, n);
            thai = thai || (letter >= 0x0E01 && letter <= 0x0E5B);
            i += n;
        }
        CPINFO info{};
        bool const twoByteLetters = GetCPInfo(page, &info) && info.MaxCharSize > 1;
        if (longest < (twoByteLetters ? 3u : 2u))
            return std::nullopt;
        // Thai Windows: see the header.
        auto const& now = name.native();
        if (page == 874 && !thai &&
            std::none_of(now.begin(), now.end(), [](wchar_t c) { return c >= 0x80 && c < 0xA0; }))
            return std::nullopt;
        return pathFromUtf8(*bytes);
    }

    std::string nameOf(fs::path const& part) {
        return pathToString(ungarbled(part).value_or(part));
    }

    std::string fromSaved(std::string_view saved, unsigned codePage) {
        if (utf8::valid(saved))
            return std::string(saved);
        return detail::narrow(fromCodePage(saved, pageOf(codePage)));
    }

    std::optional<std::string> oldSpelling(std::string_view name, unsigned codePage) {
        auto was = inCodePage(detail::widen(name), pageOf(codePage));
        return was && *was != name ? std::move(was) : std::nullopt;
    }

    RepairResult repairOnce(fs::path const& replays, fs::path const& note, RepairOptions const& options) {
        // It runs as the game starts, where nothing catches (GucciEngine::
        // initialize).
        try {
            return repair(replays, note, options);
        } catch (std::exception const& e) {
            if (options.log)
                options.log(std::string("Macro names: stopped (") + e.what() + "); the next launch tries again");
            return {};
        }
    }

#else

    std::optional<fs::path> ungarbled(fs::path const&, unsigned) {
        return std::nullopt;
    }

    std::string nameOf(fs::path const& part) {
        return pathToString(part);
    }

    std::string fromSaved(std::string_view saved, unsigned) {
        return std::string(saved);
    }

    std::optional<std::string> oldSpelling(std::string_view, unsigned) {
        return std::nullopt;
    }

    RepairResult repairOnce(fs::path const&, fs::path const&, RepairOptions const&) {
        return {};
    }

#endif

} // namespace gucci::macronames
