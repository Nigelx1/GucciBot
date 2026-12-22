// Click packs from a .zip (tools/clickpack_zip.hpp).

#include "tools/clickpack_zip.hpp"
#include "tools/share_bundle.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace gucci::clickzip {

    namespace {

        std::string lower(std::string_view s) {
            std::string out(s);
            for (char& c : out)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
            return out;
        }

        // The folders of a zip entry's name, then its file name (empty for a
        // folder's own entry). Zips use /, some Windows tools \.
        std::vector<std::string> parts(std::string_view name) {
            std::vector<std::string> out(1);
            for (char const c : name) {
                if (c == '/' || c == '\\')
                    out.emplace_back();
                else
                    out.back() += c;
            }
            return out;
        }

        // A file name for the sound: its own, with only plain characters left
        // in it, and one no other sound in its folder has.
        std::string fileName(std::string_view own, std::string const& folder, std::set<std::string>& taken) {
            auto const dot = own.rfind('.');
            std::string const ext = lower(own.substr(dot));  // isSound: there is one
            std::string stem;
            for (char const c : own.substr(0, dot)) {
                bool const keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                                  c == ' ' || c == '-' || c == '_' || c == '(' || c == ')';
                stem += keep ? c : '_';
            }
            stem = stem.substr(0, 60);
            // In front, so it's no Windows device (CON.wav) and starts with no space.
            std::string const plainStem = lower(stem);
            if (stem.empty() || stem.front() == ' ' || plainStem == "con" || plainStem == "prn" || plainStem == "aux" ||
                plainStem == "nul" || (plainStem.size() == 4 && (plainStem.starts_with("com") || plainStem.starts_with("lpt"))))
                stem = "sound " + stem;
            while (stem.back() == ' ')
                stem.pop_back();
            for (int n = 1;; ++n) {
                std::string const name = (n == 1 ? stem : stem + " " + std::to_string(n)) + ext;
                if (taken.insert(lower(folder + name)).second)
                    return folder + name;
            }
        }

        // Where a sound sits in the zip.
        struct Sound {
            std::string root;    // the folder its pack is in ("My Pack"), however deep
            std::string folder;  // its folder in the pack ("player1/clicks/"), empty for a loose one
            std::string file;
            bool sorted = false;  // in one of a pack's folders, not loose
        };

        // False for what isn't one of a pack's sounds: folders, other files,
        // a Mac's __MACOSX copies (their names start with ._), and sounds
        // deeper than a pack keeps them.
        bool place(std::string const& entry, Sound& out) {
            auto p = parts(entry);
            out.file = std::move(p.back());
            p.pop_back();
            if (out.file.empty() || out.file.front() == '.' || !isSound(out.file))
                return false;
            std::erase_if(p, [](std::string const& s) { return s.empty() || s == "."; });
            if (std::any_of(p.begin(), p.end(), [](std::string const& s) { return s == "__MACOSX" || s == ".."; }))
                return false;
            if (!p.empty()) {
                if (int const kind = kindOf(p.back()); kind >= 0) {
                    // Which of the row's two names, kept: a pack can have both.
                    std::string const own = plain(p.back());
                    for (char const* name : kFolders[static_cast<size_t>(kind)])
                        if (plain(name) == own)
                            out.folder = std::string(name) + "/";
                    out.sorted = true;
                    p.pop_back();
                }
            }
            if (!p.empty()) {
                std::string const own = plain(p.back());
                if (own == "player1" || own == "player2") {
                    out.folder = own + "/" + out.folder;
                    p.pop_back();
                } else if (!out.sorted && std::any_of(p.begin(), p.end(), [](std::string const& s) { return kindOf(s) >= 0; })) {
                    return false;  // clicks/more/1.wav
                }
            }
            for (auto const& s : p)
                out.root += s + "/";
            return true;
        }

    } // namespace

    std::string plain(std::string_view folder) {
        std::string out = lower(folder);
        std::erase_if(out, [](char c) { return c == ' ' || c == '_' || c == '-'; });
        return out;
    }

    int kindOf(std::string_view folder) {
        std::string const want = plain(folder);
        for (size_t k = 0; k < kFolders.size(); ++k)
            for (char const* name : kFolders[k])
                if (plain(name) == want)
                    return static_cast<int>(k);
        return -1;
    }

    bool isSound(std::string_view fileName) {
        auto const dot = fileName.rfind('.');
        if (dot == std::string_view::npos)
            return false;
        std::string const ext = lower(fileName.substr(dot));
        return ext == ".wav" || ext == ".mp3" || ext == ".ogg" || ext == ".flac" || ext == ".aif" || ext == ".aiff";
    }

    Result unpack(std::span<uint8_t const> zip,
                  std::function<bool(std::string const& place, std::vector<uint8_t> const& bytes)> const& put) {
        Result r;
        bundle::Limits const limits{20000, kMaxSound, kMaxSounds};

        // What's in it, first: which folder of the zip is the pack.
        std::map<std::string, Sound> sounds;  // by the entry's name
        std::map<std::string, std::pair<int, int>> roots;  // sounds in a pack's folders, loose ones
        std::string error;
        bool ok = bundle::readZip(
            zip, limits,
            [&](std::string const& name) {
                Sound s;
                if (place(name, s)) {
                    auto& count = roots[s.root];
                    ++(s.sorted ? count.first : count.second);
                    sounds.emplace(name, std::move(s));
                }
                return false;
            },
            [](bundle::Entry&&, std::string&) { return true; }, error);
        if (!ok) {
            r.problem = "can't be read: " + error;
            return r;
        }
        if (sounds.empty()) {
            r.problem = "has no sounds in it";
            return r;
        }
        // One with a pack's folders before any that only has loose sounds.
        std::string const root = std::max_element(roots.begin(), roots.end(), [](auto const& a, auto const& b) {
                                     return a.second < b.second;
                                 })->first;

        std::set<std::string> taken;
        bool stopped = false;
        ok = bundle::readZip(
            zip, limits,
            [&](std::string const& name) {
                auto const it = sounds.find(name);
                if (it == sounds.end())
                    return false;
                if (it->second.root == root)
                    return true;
                ++r.leftOut;
                return false;
            },
            [&](bundle::Entry&& e, std::string&) {
                Sound const& s = sounds.at(e.name);
                if (e.bytes.empty())
                    return true;
                if (!put(fileName(s.file, s.folder, taken), e.bytes)) {
                    stopped = true;
                    return false;
                }
                ++r.sounds;
                return true;
            },
            error);
        if (stopped)
            r.problem = "couldn't be unpacked";
        else if (!ok)
            r.problem = "can't be read: " + error;
        else if (r.sounds == 0)
            r.problem = "has no sounds in it";
        return r;
    }

} // namespace gucci::clickzip
