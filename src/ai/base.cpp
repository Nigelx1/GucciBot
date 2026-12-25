#include "ai/base.hpp"

#include "ai/net.hpp"
#include "ai/observe.hpp"
#include "ai/pilot.hpp"
#include "ai/record.hpp"  // aiRoot
#include "core/geode_compat.hpp"  // gucci::pathToString

#include <Geode/Geode.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iterator>
#include <system_error>

using namespace geode::prelude;
namespace fs = std::filesystem;

namespace gucci::ai::base {

    namespace {
        constexpr const char* kKey = "pf_ai_base";
        constexpr const char* kLevel = "level";
        constexpr const char* kOwn = "own";
        constexpr const char* kImport = "import/";
        // Ours is under 1 MB. Room for one 80 times as big; more than that
        // would take minutes for one attempt anyway.
        constexpr uintmax_t kMaxFile = 64u << 20;
        constexpr size_t kMaxListed = 200;

        fs::path weights() {
            return aiRoot() / "weights";
        }

        // Letters, digits, spaces and a few marks: it becomes a file name, and
        // the file may come from anyone.
        std::string fileSafe(std::string const& s) {
            std::string out;
            for (unsigned char c : s) {
                if (std::isalnum(c) || c == ' ' || c == '-' || c == '_' || c == '(' || c == ')') out += (char)c;
                else if (out.empty() || out.back() != '_') out += '_';
            }
            out = out.substr(0, 60);
            auto const from = out.find_first_not_of(" _");
            out = from == std::string::npos ? "" : out.substr(from);
            while (!out.empty() && (out.back() == ' ' || out.back() == '_')) out.pop_back();
            return out.empty() ? "AI" : out;
        }

        // "Nov 4, 2026": when a file was last written.
        std::string day(fs::path const& p) {
            std::error_code ec;
            auto const at = fs::last_write_time(p, ec);
            if (ec) return {};
            // Through both clocks' "now": clock_cast isn't everywhere GucciBot builds.
            auto const sys = std::chrono::system_clock::now() +
                             std::chrono::duration_cast<std::chrono::system_clock::duration>(
                                 at - fs::file_time_type::clock::now());
            std::time_t const t = std::chrono::system_clock::to_time_t(sys);
            std::tm const* tm = std::localtime(&t);
            constexpr const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
            if (!tm || tm->tm_mon < 0 || tm->tm_mon > 11) return {};
            return fmt::format("{} {}, {}", kMonths[tm->tm_mon], tm->tm_mday, tm->tm_year + 1900);
        }

        bool readAll(fs::path const& p, std::vector<uint8_t>& out) {
            std::ifstream f(p, std::ios::binary);
            if (!f.is_open()) return false;
            out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
            return !f.bad();
        }

        bool sameFile(fs::path const& p, std::vector<uint8_t> const& bytes) {
            std::error_code ec;
            if (fs::file_size(p, ec) != bytes.size() || ec) return false;
            std::vector<uint8_t> other;
            return readAll(p, other) && other == bytes;
        }

        // Whole or not at all: a full disk leaves no half file in the list.
        bool writeAll(fs::path const& to, std::vector<uint8_t> const& bytes) {
            auto tmp = to;
            tmp += ".tmp";
            bool ok = false;
            {
                std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
                f.write(reinterpret_cast<char const*>(bytes.data()), (std::streamsize)bytes.size());
                f.flush();
                ok = (bool)f;
            }
            std::error_code ec;
            if (ok) fs::rename(tmp, to, ec);
            if (ok && !ec) return true;
            fs::remove(tmp, ec);
            return false;
        }

        // <dir>/<name>.gbnn, or "<name> (2)" and on when that holds another
        // AI. `have`: the very same one is there already.
        fs::path freeName(fs::path const& dir, std::string const& name, std::vector<uint8_t> const& bytes, bool& have) {
            have = false;
            std::error_code ec;
            for (int i = 1; i < 1000; ++i) {
                auto const p = dir / (i == 1 ? name + ".gbnn" : fmt::format("{} ({}).gbnn", name, i));
                if (!fs::exists(p, ec)) return p;
                if (sameFile(p, bytes)) {
                    have = true;
                    return p;
                }
            }
            return {};
        }

        // Why these bytes can't play ("": they can).
        std::string problem(std::vector<uint8_t> const& bytes) {
            net::Net n;
            std::string why;
            if (!n.load(bytes.data(), bytes.size(), "", why)) return "it isn't an AI from GucciBot, or part of it is missing (" + why + ")";
            if (n.layoutHash() != obs::layoutHash())
                return "it was trained for another version of GucciBot, whose AI sees the level differently";
            return pilot::pilotProblem(n);
        }

        // What self-training wrote beside a level's network (pilot.cpp, saveLevelNet).
        matjson::Value side(fs::path file) {
            file.replace_extension(".json");
            std::ifstream f(file, std::ios::binary);
            std::string const text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            auto parsed = matjson::parse(text);
            return parsed ? std::move(parsed).unwrap() : matjson::Value::object();
        }

        int64_t openLevel() {
            auto* pl = PlayLayer::get();
            return pl && pl->m_level ? (int64_t)pl->m_level->m_levelID.value() : 0;
        }

        std::vector<Entry> g_entries;
        int64_t g_level = 0;
        std::chrono::steady_clock::time_point g_looked;
        bool g_stale = true;

        void look() {
            g_entries.clear();
            g_entries.push_back({"", "Built-in", "Comes with GucciBot: trained on human play, then on its own runs.", {}});
            std::error_code ec;
            if (g_level > 0) {
                if (auto const p = weights() / "levels" / (std::to_string(g_level) + ".gbnn"); fs::is_regular_file(p, ec)) {
                    double const to = side(p)["learned_from_percent"].asDouble().unwrapOr(0.0);
                    g_entries.push_back({kLevel, "Self-trained on this level",
                                         fmt::format("Trained {}{}.", day(p),
                                                     to >= 100.0 ? ", on a run that finished it"
                                                     : to > 0.0  ? fmt::format(", on a run to {:.1f}%", to)
                                                                 : std::string()),
                                         p});
                }
            }
            if (auto const p = weights() / "pilot.gbnn"; fs::is_regular_file(p, ec))
                g_entries.push_back({kOwn, "Self-trained", fmt::format("Trained {} (pilot.gbnn in the AI folder).", day(p)), p});
            std::vector<Entry> got;
            for (auto it = fs::directory_iterator(importedDir(), fs::directory_options::skip_permission_denied, ec);
                 !ec && it != fs::directory_iterator() && got.size() < kMaxListed; it.increment(ec)) {
                std::error_code e;
                auto const& p = it->path();
                if (p.extension() != ".gbnn" || !it->is_regular_file(e)) continue;
                got.push_back({kImport + gucci::pathToString(p.filename()), gucci::pathToString(p.stem()),
                               fmt::format("Imported {}.", day(p)), p});
            }
            std::sort(got.begin(), got.end(), [](Entry const& a, Entry const& b) { return a.name < b.name; });
            g_entries.insert(g_entries.end(), got.begin(), got.end());
        }
    } // namespace

    fs::path importedDir() {
        return weights() / "imported";
    }

    fs::path exportedDir() {
        return aiRoot() / "exported";
    }

    std::vector<Entry> const& entries() {
        // The page asks every frame: the folders are looked at again once a
        // second, or when something changed them.
        auto const now = std::chrono::steady_clock::now();
        auto const level = openLevel();
        if (g_stale || level != g_level || now - g_looked > std::chrono::seconds(1)) {
            g_stale = false;
            g_level = level;
            g_looked = now;
            look();
        }
        return g_entries;
    }

    std::string pickedId() {
        return Mod::get()->getSavedValue<std::string>(kKey, "");
    }

    Entry picked() {
        auto const id = pickedId();
        auto const& all = entries();
        for (auto const& e : all)
            if (e.id == id) return e;
        return all.front();
    }

    void pick(std::string const& id) {
        Mod::get()->setSavedValue<std::string>(kKey, id);
        changed();
    }

    void changed() {
        g_stale = true;
    }

    Result importFile(fs::path const& file) {
        auto const shown = gucci::pathToString(file.filename());
        std::error_code ec;
        auto const size = fs::file_size(file, ec);
        if (ec) return {false, fmt::format("Couldn't open {}.", shown), {}};
        if (size > kMaxFile) return {false, fmt::format("{} is far too big to be an AI.", shown), {}};
        std::vector<uint8_t> bytes;
        if (!readAll(file, bytes)) return {false, fmt::format("Couldn't read {}.", shown), {}};
        if (auto const why = problem(bytes); !why.empty())
            return {false, fmt::format("{} can't be used: {}.", shown, why), {}};
        fs::create_directories(importedDir(), ec);
        bool have = false;
        auto const to = freeName(importedDir(), fileSafe(gucci::pathToString(file.stem())), bytes, have);
        if (to.empty() || (!have && !writeAll(to, bytes)))
            return {false, "Couldn't save a copy of it: is the disk full?", {}};
        auto id = kImport + gucci::pathToString(to.filename());
        auto name = gucci::pathToString(to.stem());
        if (have) {
            // "wave ai" and "Wave AI" are one file on most disks: the list has
            // the name it was kept under.
            changed();
            for (auto const& e : entries()) {
                std::error_code same;
                if (e.file.empty() || !fs::equivalent(e.file, to, same)) continue;
                id = e.id;
                name = e.name;
                break;
            }
        }
        pick(id);
        log::info("[AI] Import: {} {} as {}", shown, have ? "is there already," : "kept", gucci::pathToString(to));
        return {true,
                have ? fmt::format("You already have this one: it's {}, and it's picked now.", name)
                     : fmt::format("Imported {}. It's picked now.", name),
                to};
    }

    std::string called(Entry const& e) {
        if (e.id == kLevel) return "this level's self-trained AI";
        if (e.id == kOwn) return "your self-trained AI";
        return e.file.empty() ? std::string("the built-in AI") : e.name;
    }

    Result remove(fs::path const& file) {
        changed();
        for (auto const& each : entries()) {
            if (each.file.empty() || each.file != file) continue;
            Entry const e = each;  // the list is made again below
            std::error_code ec;
            if (!fs::remove(e.file, ec) || ec)
                return {false, fmt::format("Couldn't delete {}: is something else using its file?", called(e)), {}};
            if (e.id == kLevel) {
                auto beside = e.file;  // what self-training wrote about it
                beside.replace_extension(".json");
                fs::remove(beside, ec);
            }
            bool const was = pickedId() == e.id;
            if (was) pick("");
            changed();
            log::info("[AI] Deleted {}", gucci::pathToString(e.file));
            return {true, fmt::format("Deleted {}.{}", called(e), was ? " The built-in one is picked now." : ""), {}};
        }
        return {false, "That AI isn't there anymore.", {}};
    }

    Result exportPicked() {
        auto const e = picked();
        if (e.file.empty()) return {false, "The built-in AI comes with GucciBot, so there's nothing to send.", {}};
        std::vector<uint8_t> bytes;
        if (!readAll(e.file, bytes)) return {false, "Couldn't read its file.", {}};
        std::string name = e.id == kOwn ? "My AI" : e.name;
        if (e.id == kLevel) {
            auto const level = side(e.file)["level_name"].asString().unwrapOr("");
            name = level.empty() ? "My AI" : level + " AI";
        }
        std::error_code ec;
        fs::create_directories(exportedDir(), ec);
        bool have = false;
        auto const to = freeName(exportedDir(), fileSafe(name), bytes, have);
        if (to.empty() || (!have && !writeAll(to, bytes)))
            return {false, "Couldn't save the file: is the disk full?", {}};
        log::info("[AI] Export: {} to {}", gucci::pathToString(e.file), gucci::pathToString(to));
        return {true, fmt::format("Saved as {}. Send that file; Import opens it.", gucci::pathToString(to.filename())), to};
    }

} // namespace gucci::ai::base
