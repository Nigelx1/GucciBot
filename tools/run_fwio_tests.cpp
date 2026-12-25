// Calculate's settings import and export (src/analysis/ac/fw_import_rules.hpp),
// outside the game. Run by run_tests.bat. What Paste settings and Import from
// file accept and refuse (empty, not JSON, other JSON, too long), how one
// setting is read (a missing key keeps its value, the wrong kind of value is
// refused, a number outside the limits is clamped, a whole-number setting
// refuses 5.5), floats written short that read back as the same float, a
// band's text, sound and picture emptied when they aren't UTF-8 (tools/utf8.hpp),
// and a settings text's band sound or picture kept only when it names a file
// in the mod's own folders the way the mod names one (in bands/, or one of
// the mod's own band sounds byte for byte), never a network path, with a bell
// an older build saved as a full path into fw_assets named by its own name,
// and only a sound as a sound and a picture as a picture, by the band
// editor's pickers' lists; and the checks on a band's file before the mod
// opens it, and the name the file system has for it (tools/band_path.hpp).
// Then Calculate's built-in presets (src/analysis/ac/fw_presets.hpp), each read
// the way a press reads it, against the settings tables themselves, and Speed's
// count against the defaults' with bands of every kind. Then which releases
// Calculate measures (src/analysis/ac/release_rules.hpp), in every mode with
// every combination of its switches.
#include "analysis/ac/band_pick.hpp"
#include "analysis/ac/fw_import_rules.hpp"
#include "analysis/ac/fw_presets.hpp"
#include "analysis/ac/release_rules.hpp"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)
// kernel32's, declared here rather than through <windows.h> and its macros:
// the 8.3 short name of a file, for the onDisk check.
extern "C" __declspec(dllimport) unsigned long __stdcall GetShortPathNameW(wchar_t const* longPath, wchar_t* shortPath,
                                                                          unsigned long size);
#endif

using namespace gucci::fwio;

static int fails = 0;
#define CHECK(c)                                             \
    do {                                                     \
        if (!(c)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #c); \
            fails++;                                         \
        }                                                    \
    } while (0)

static std::string wrap(std::string const& settings) {
    return std::string("{\"kind\":\"Calculate settings\",\"format\":1,\"version\":\"v2.0.2\",\"settings\":") + settings +
           "}";
}

static matjson::Value settingsFrom(std::string const& settings) {
    auto o = open(wrap(settings));
    return o.settings;
}

// A float written as exportText writes it, read back as planImport reads it.
static float roundTrip(float f) {
    auto s = matjson::Value::object();
    s["x"] = matjson::Value(shortFloat(f));
    auto root = matjson::Value::object();
    root["kind"] = kKind;
    root["format"] = kFormat;
    root["settings"] = s;
    auto const o = open(root.dump(matjson::NO_INDENTATION));
    double d = -1.0;
    if (o.error != Error::None || readNumber(o.settings, "x", -1e300, 1e300, false, d) != Got::Read)
        return -12345.f;
    return static_cast<float>(d);
}

// The names a settings text may give a band's file, written out here apart
// from tools/band_path.hpp's modsOwnName: one in bands/ (either slash), or
// for a sound one of the mod's own band sounds, byte for byte (the bells,
// fw_default.mp3 and the clip for each window).
static bool ownBandName(std::string const& t, gucci::bandpath::Kind kind) {
    if (t.starts_with("bands/") || t.starts_with("bands\\"))
        return t.size() > 6;
    static std::set<std::string> const sounds = {
        "fw_1.wav",   "fw_2.wav",   "fw_3.wav",   "fw_4.wav",   "fw_5_6.wav", "fw_7_8.wav", "fw_9_12.wav", "fw_default.mp3",
        "0f SFX.mp3", "1f SFX.mp3", "2f SFX.mp3", "3f SFX.mp3", "4f SFX.mp3", "5f SFX.mp3", "6f SFX.mp3"};
    return kind == gucci::bandpath::Kind::Sound && sounds.contains(t);
}

// A band as the presets see it: its edges, and whether it's shown.
struct Band {
    float min = 0.f, max = 0.f;
    bool shown = true;
};

// The band a whole window goes in, picked as the page and the analyzer pick it
// (band_pick.hpp), or -1: in none, or in a hidden one.
static int shownBand(std::vector<Band> const& bands, int frames) {
    int const at = gucci::bandpick::pick(
        bands.size(), [&](std::size_t i) { return gucci::bandpick::Edges{bands[i].min, bands[i].max}; }, frames,
        frames);
    return at >= 0 && bands[static_cast<std::size_t>(at)].shown ? at : -1;
}

// The mod's own bands.
static std::vector<Band> const kOwnBands = {{0, 1}, {2, 2}, {3, 3}, {4, 4}, {5, 6}, {7, 8}, {9, 10}};

// The presets (GucciBot, 2026-12-22). Each text is read as a press reads
// it, one setting after another against its own limits: every one known,
// the right kind and inside them, so a preset never says a setting was
// skipped or set to the nearest value allowed. The tables and the defaults
// are read out of the source (fw_settings_store.cpp and shim.hpp build only
// with the game), from the repo root, as run_tests.bat runs this.
static void presets() {
    auto const readAll = [](char const* path) {
        std::ifstream f(path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    };
    std::string const store = readAll("src/analysis/ac/fw_settings_store.cpp");
    std::string shim = readAll("src/analysis/ac/shim.hpp");
    std::string const analyzer = readAll("src/analysis/ac/framewindow.hpp");
    std::string const storeHeader = readAll("src/analysis/ac/fw_settings_store.hpp");
    auto const structAt = shim.find("struct FrameWindowSettings {");
    CHECK(structAt != std::string::npos);
    shim = structAt == std::string::npos ? std::string() : shim.substr(structAt, shim.find("\n};", structAt) - structAt);
    // The limits the tables name instead of writing out.
    CHECK(analyzer.find(" MAX_SWEEP = 32;") != std::string::npos);
    CHECK(analyzer.find(" MIN_HORIZON = 12;") != std::string::npos);
    CHECK(analyzer.find(" MAX_CBF_HZ = 32000000000LL;") != std::string::npos);
    CHECK(storeHeader.find(" kBandWindowMax = 999;") != std::string::npos);
    auto const number = [](std::string const& t) {
        static std::map<std::string, double> const named = {{"FWA::MAX_SWEEP", 32.0},
                                                            {"2 * FWA::MAX_SWEEP + 1", 65.0},
                                                            {"FWA::MIN_HORIZON", 12.0},
                                                            {"FWA::MAX_CBF_HZ", 32000000000.0},
                                                            {"kBandWindowMax", 999.0},
                                                            {"static_cast<float>(kBandWindowMax)", 999.0}};
        if (auto const it = named.find(t); it != named.end())
            return it->second;
        char* end = nullptr;
        double const d = std::strtod(t.c_str(), &end);
        bool const read = end != t.c_str() && (*end == '\0' || (*end == 'f' && end[1] == '\0'));
        if (!read)
            std::printf("a number this test can't read: %s\n", t.c_str());
        CHECK(read);
        return d;
    };

    struct Setting {
        char kind = 0;  // b(ool), i(nt), d(ouble) or f(loat)
        double lo = 0.0, hi = 0.0;
        std::string starts;  // its default, as shim.hpp writes it
    };
    std::map<std::string, Setting> settings;
    for (auto const& [table, kind] : std::vector<std::pair<std::string, char>>{
             {"kFlags[] = {", 'b'}, {"kInts[] = {", 'i'}, {"kInt64s[] = {", 'i'}, {"kDoubles[] = {", 'd'},
             {"kFloats[] = {", 'f'}}) {
        auto at = store.find(table);
        CHECK(at != std::string::npos);
        auto const end = store.find("\n        };", at);
        int rows = 0;
        while (at != std::string::npos && (at = store.find("{\"fwac_", at)) < end) {
            std::string const row = store.substr(at + 1, store.find('}', at) - at - 1);
            std::vector<std::string> parts;
            for (std::size_t from = 0; from <= row.size();) {
                auto const to = std::min(row.find(", ", from), row.size());
                parts.push_back(row.substr(from, to - from));
                from = to + 2;
            }
            CHECK(parts.size() >= (kind == 'b' ? 2u : 4u) && parts[1].starts_with("&FW::"));
            if (parts.size() < (kind == 'b' ? 2u : 4u))
                break;
            Setting one;
            one.kind = kind;
            if (kind != 'b') {
                one.lo = number(parts[2]);
                one.hi = number(parts[3]);
            }
            std::string const member = " " + parts[1].substr(5) + " = ";
            auto const def = shim.find(member);
            CHECK(def != std::string::npos);
            if (def != std::string::npos)
                one.starts = shim.substr(def + member.size(), shim.find(';', def) - def - member.size());
            settings[parts[0].substr(1, parts[0].size() - 2)] = one;
            rows++;
            at += row.size();
        }
        CHECK(rows > 0);
    }

    // What Export writes beside the counting settings: how the windows
    // look and sound, L*'s inputs, and the page's own switches. Speed,
    // Accuracy and Defaults hold none of these and all the rest, so a new
    // setting fails here until it's in the presets or in this list.
    std::set<std::string> const look = {
        "fwac_enabled", "fwac_cbf_whole_markers", "fwac_show_setup_range", "fwac_mark_setup_varying",
        "fwac_setup_hold_modes", "fwac_show_hz", "fwac_analysis_visuals", "fwac_lock_camera", "fwac_hide_spawn",
        "fwac_leg_trail", "fwac_show_markers", "fwac_show_desynced", "fwac_show_timing", "fwac_show_hud",
        "fwac_play_sounds", "fwac_circle_skin", "fwac_lstar_enabled", "fwac_lstar_hud", "fwac_lstar_use_nerve",
        "fwac_lstar_use_fatigue", "fwac_lstar_use_cps", "fwac_lstar_respawn", "fwac_lstar_target",
        "fwac_lstar_nerve", "fwac_lstar_fatigue", "fwac_lstar_cps", "fwac_label_releases",
        "fwac_subframe_decimals", "fwac_label_window", "fwac_label_test_count", "fwac_label_cbf",
        "fwac_sound_volume", "fwac_marker_radius", "fwac_marker_scale", "fwac_circle_dot",
        "fwac_circle_per_frame", "fwac_circle_max", "fwac_hud_scale", "fwac_lstar_hud_scale", "fwac_ring_width"};
    std::set<std::string> counting, exported = {"fw_default_look", "fw_default_look_bells", "fwac_tiers"};
    for (auto const& [key, one] : settings) {
        if (localOnly(key))
            continue;
        exported.insert(key);
        if (!look.contains(key))
            counting.insert(key);
    }
    for (auto const& key : look)
        CHECK(settings.contains(key) && !localOnly(key));

    auto const listed = [](char const* what, std::set<std::string> const& a, std::set<std::string> const& b) {
        for (auto const& key : a)
            if (!b.contains(key))
                std::printf("preset %s: %s (src/analysis/ac/fw_presets.hpp)\n", what, key.c_str());
    };
    std::set<std::string> names;
    auto const own = [](int frames) { return shownBand(kOwnBands, frames) >= 0; };
    for (auto const& p : gucci::fwpresets::kPresets) {
        std::string const name = p.name;
        CHECK(!name.empty() && names.insert(name).second);
        // No name is "" (that's the clipboard, in the question), and only a
        // preset hidden under the GBot disguise names GucciBot's maker.
        std::string const hint = gucci::fwpresets::hintFor(p, own);
        std::string const words = name + " | " + p.from + " | " + hint;
        CHECK(std::string(p.from).size() > 0 && hint.ends_with("."));
        CHECK(words.find("Gucci") == std::string::npos);
        CHECK(p.named == (words.find("Nigel") != std::string::npos));

        // What a press reads, with the mod's own bands (speedAndBands has others).
        std::string const text = gucci::fwpresets::textFor(p, own);
        auto const o = open(text);
        CHECK(o.error == Error::None);
        CHECK(countLocalOnly(o.settings) == 0);
        // No file or folder of anyone's: not one slash in the whole text.
        CHECK(text.find_first_of("\\/") == std::string::npos);

        std::set<std::string> has;
        int fromDefaults = 0;
        std::string differs;
        for (auto const& v : o.settings) {
            std::string const key = v.getKey().value_or("");
            CHECK(has.insert(key).second);  // written once
            if (key == "fw_default_look" || key == "fw_default_look_bells") {
                bool on = false;
                CHECK(readFlag(o.settings, key, on) == Got::Read);
                continue;
            }
            if (key == "fwac_tiers") {
                // Every band comes in, with a sound the mod comes with and
                // no picture: nothing here names a file on anyone's PC.
                auto const bands = bandList(v.dump(matjson::NO_INDENTATION), kMaxBands);
                CHECK(bands && bands->size() == v.size() && v.size() > 0);
                for (std::size_t i = 0; bands && i < bands->size(); i++) {
                    auto const audio = (*bands)[i]["audio"].asString().unwrapOr("?");
                    CHECK(audio.empty() || (bandFile(audio, gucci::bandpath::Kind::Sound) == audio &&
                                            ownBandName(audio, gucci::bandpath::Kind::Sound) &&
                                            !audio.starts_with("bands")));
                    CHECK((*bands)[i]["image"].asString().unwrapOr("?").empty());
                }
                continue;
            }
            auto const it = settings.find(key);
            CHECK(it != settings.end());
            if (it == settings.end()) {
                std::printf("preset %s: no setting called %s\n", p.name, key.c_str());
                continue;
            }
            auto const& one = it->second;
            Got got = Got::Missing;
            bool same = false;
            if (one.kind == 'b') {
                bool on = false;
                got = readFlag(o.settings, key, on);
                same = on == (one.starts == "true");
            } else if (one.kind == 'f') {
                float f = 0.f;
                got = readFloat(o.settings, key, static_cast<float>(one.lo), static_cast<float>(one.hi), f);
                same = f == static_cast<float>(number(one.starts));
            } else {
                double d = 0.0;
                got = readNumber(o.settings, key, one.lo, one.hi, one.kind == 'i', d);
                same = d == number(one.starts);
            }
            CHECK(got == Got::Read);
            if (got != Got::Read)
                std::printf("preset %s: %s isn't a value the setting can hold\n", p.name, key.c_str());
            if (!same) {
                fromDefaults++;
                differs += " " + key.substr(5);
            }
        }
        auto const& want = p.named ? exported : counting;
        listed((name + " has no").c_str(), want, has);
        listed((name + " shouldn't have").c_str(), has, want);
        CHECK(has == want);
        CHECK((name == "Defaults") == (fromDefaults == 0));
        std::printf("fwio: preset %s: %zu settings read, %d not the defaults%s%s\n", p.name, has.size(), fromDefaults,
                    differs.empty() ? "" : ":", differs.c_str());
    }
    CHECK(names == (std::set<std::string>{"Speed", "Accuracy", "Nigel's", "Defaults"}));
}

// One click counted as advanceSweep (framewindow.cpp) counts it: the macro's own
// timing, then earlier ones until one dies or the Search distance ends, then later
// ones, stopping where Max window is reached (N+, kept as that many frames).
// `earlier` and `later` are how far it can move each way and live.
struct Counted {
    int window = 1;
    bool wide = false;
    int tests = 1;
};
static Counted countClick(int earlier, int later, int search, int maxWindow) {
    Counted c;
    for (int const lives : {earlier, later}) {
        for (int shift = 1; shift <= search; shift++) {
            c.tests++;
            if (shift > lives)
                break;
            c.window++;
            if (maxWindow > 0 && c.window >= maxWindow) {
                c.wide = true;
                return c;
            }
        }
    }
    return c;
}

// Speed against the defaults, whatever the bands (GucciBot, 2026-12-22; the review
// of that day: with bands to 12, every easy click landed in the 9-12 one). A click
// whose window is in a band has the same window with Speed, any other click is in
// no band with it either, and Speed never tests more.
static void speedAndBands() {
    using namespace gucci::fwpresets;
    Preset const* speed = nullptr;
    for (auto const& p : kPresets)
        if (p.byBands) {
            CHECK(speed == nullptr && std::string(p.name) == "Speed");
            speed = &p;
        }
    CHECK(speed != nullptr);
    if (!speed)
        return;
    auto const setting = [](std::string_view text, char const* key) {
        double d = -1.0;
        CHECK(readNumber(open(text).settings, key, -1e9, 1e9, true, d) == Got::Read);
        return static_cast<int>(d);
    };
    // What the comparison is against: the defaults' own count.
    CHECK(setting(kDefaults, "fwac_sweep_range") == kDefaultSearch && setting(kDefaults, "fwac_max_window") == 0);

    auto const same = [&](std::vector<Band> const& bands, CountLimits lim) {
        for (int earlier = 0; earlier <= 32; earlier++)
            for (int later = 0; later <= 32; later++) {
                auto const d = countClick(earlier, later, kDefaultSearch, 0);
                auto const s = countClick(earlier, later, lim.searchDistance, lim.maxWindow);
                int const band = shownBand(bands, d.window);
                if (band != shownBand(bands, s.window) || (band >= 0 && (s.window != d.window || s.wide)) ||
                    s.tests > d.tests)
                    return false;
            }
        return true;
    };
    auto const with = [](Band b) {
        auto bands = kOwnBands;
        bands.push_back(b);
        return bands;
    };
    // The bug itself: a Max window of 11 with bands to 12. And with a band that
    // never ends, where every count stays in its band but L* would take the easy
    // ones as 11 frames.
    std::vector<Band> to12 = kOwnBands;
    to12.back() = {9, 12};
    CHECK(same(kOwnBands, {10, 11}) && !same(to12, {10, 11}) && !same(with({11, 999}), {10, 11}));

    struct Example {
        char const* what;
        std::vector<Band> bands;
        int search, max;
    };
    std::vector<Example> const examples = {
        {"the mod's own bands", kOwnBands, 10, 11},
        {"no bands", {}, 10, 11},
        {"to 12", to12, 12, 13},
        {"one more at 14 to 16", with({14, 16}), 14, 17},
        {"a hidden one at 11 to 14", with({11, 14, false}), 10, 11},
        {"11.5 to 12.5", with({11.5f, 12.5f}), 12, 13},
        {"to 28", with({11, 28}), 14, 29},
        {"to 29, the defaults' widest", with({11, 29}), 14, 0},
        {"11 and up", with({11, 999}), 14, 0},
        {"30 and up, past what the defaults count", with({30, 999}), 10, 11},
    };
    auto const base = open(speed->text).settings;
    for (auto const& e : examples) {
        auto const in = [&](int frames) { return shownBand(e.bands, frames) >= 0; };
        auto const lim = countLimits(in);
        bool const right = lim.searchDistance == e.search && lim.maxWindow == e.max && same(e.bands, lim);
        if (!right)
            std::printf("Speed with %s: Search distance %d, Max window %d\n", e.what, lim.searchDistance,
                        lim.maxWindow);
        CHECK(right);
        // The text a press imports says those two, and is the preset's own in all
        // the rest (in those two as well with the mod's own bands: the text as it
        // stands in the file is theirs).
        std::string const text = textFor(*speed, in);
        CHECK(setting(text, "fwac_sweep_range") == e.search && setting(text, "fwac_max_window") == e.max);
        auto const o = open(text);
        CHECK(o.error == Error::None && o.settings.size() == base.size());
        for (auto const& v : base) {
            std::string const key = v.getKey().value_or("");
            if (&e == &examples.front() || (key != "fwac_sweep_range" && key != "fwac_max_window"))
                CHECK(o.settings.contains(key) && o.settings[key].dump(0) == v.dump(0));
        }
        // And so does the sentence under the button.
        std::string const hint = hintFor(*speed, in);
        std::string const says = " over " + std::to_string(e.max - 1) + " frames just shows as " +
                                 std::to_string(e.max) + "+.";
        CHECK(e.max > 0 ? hint.ends_with(says) : hint.ends_with(".") && hint.find('+') == std::string::npos);
    }

    // Bands at random: overlapping, hidden, with decimals, with gaps, without an end.
    std::mt19937 rng(1222);
    auto const upTo = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n + 1)); };
    int off = 0, further = 0;
    int const sets = 4000;
    for (int k = 0; k < sets; k++) {
        std::vector<Band> bands(static_cast<std::size_t>(upTo(8)));
        for (auto& b : bands) {
            b.min = static_cast<float>(upTo(34)) + (upTo(4) == 0 ? 0.5f : 0.f);
            b.max = upTo(11) == 0 ? 999.f : b.min + static_cast<float>(upTo(8)) + (upTo(4) == 0 ? 0.25f : 0.f);
            b.shown = upTo(4) != 0;
        }
        auto const in = [&](int frames) { return shownBand(bands, frames) >= 0; };
        auto const lim = countLimits(in);
        // The last part: right after a press, the page's note on Max window
        // (maxWindowNote, pages/calculate.cpp) has nothing to say.
        bool const right = same(bands, lim) && lim.searchDistance >= 10 && lim.searchDistance <= kDefaultSearch &&
                           (lim.maxWindow == 0 ||
                            (lim.maxWindow >= 11 &&
                             pastBands(lim.maxWindow, 2 * lim.searchDistance + 1, in) == lim.maxWindow));
        CHECK(right);
        if (!right) {
            std::printf("Speed with random bands %d: Search distance %d, Max window %d\n", k, lim.searchDistance,
                        lim.maxWindow);
            break;
        }
        off += lim.maxWindow == 0;
        further += lim.maxWindow > 11;
    }
    CHECK(off > sets / 20 && further > sets / 20 && off + further < sets);
    std::printf("fwio: Speed counts as the defaults do with %zu example bands and %d random ones (%d with no Max window, "
                "%d with one past 11)\n",
                examples.size(), sets, off, further);
}

// Which releases Calculate measures (GucciBot, 2026-12-22). The rule from before
// Dash orb releases is written out again here, mode by mode, so a release that
// ends no dash, and every one with that switch off, must come out as it did.
static void releases() {
    auto const before = [](char mode, bool afterOrb, bool ship, bool all, bool orbSkip) {
        switch (mode) {
            case 'V': return true;                       // wave: always
            case 'H':                                    // ship
            case 'W': return ship;                       // and swing: their switch
            case 'R': return !(orbSkip && afterOrb);     // robot: not after an orb
            default: return all;                         // cube, ball, UFO, spider
        }
    };
    int looked = 0, dashOnly = 0;
    for (char const mode : {'C', 'B', 'U', 'S', 'R', 'V', 'H', 'W'})
        for (int bits = 0; bits < 64; bits++) {
            bool const endsDash = bits & 1, afterOrb = bits & 2;
            gucci::releases::Switches on;
            on.dash = bits & 4;
            on.ship = bits & 8;
            on.all = bits & 16;
            on.orbSkip = bits & 32;
            bool const got = gucci::releases::measured(mode, endsDash, afterOrb, on);
            bool const old = before(mode, afterOrb, on.ship, on.all, on.orbSkip);
            CHECK(got == (old || (endsDash && on.dash)));
            looked++;
            dashOnly += got && !old;
        }
    // As the page starts: a dash orb's release counts in all eight modes,
    // after another orb too. The others as before: wave, ship and swing, and
    // robot unless it's after an orb.
    gucci::releases::Switches const start;
    CHECK(start.dash && start.ship && !start.all && start.orbSkip);
    for (char const mode : {'C', 'B', 'U', 'S', 'R', 'V', 'H', 'W'}) {
        CHECK(gucci::releases::measured(mode, true, false, start));
        CHECK(gucci::releases::measured(mode, true, true, start));
        bool const air = mode == 'V' || mode == 'H' || mode == 'W';
        CHECK(gucci::releases::measured(mode, false, false, start) == (air || mode == 'R'));
        CHECK(gucci::releases::measured(mode, false, true, start) == air);
    }
    std::printf("fwio: releases: %d of a mode, its release and the switches, %d measured only for ending a dash\n",
                looked, dashOnly);
}

int main() {
    int cases = 0;

    // What open() refuses, and what it takes.
    {
        cases++;
        CHECK(open("").error == Error::Empty);
        CHECK(open(" \r\n\t ").error == Error::Empty);
        CHECK(open("\xEF\xBB\xBF").error == Error::Empty);
        CHECK(open("hello").error == Error::NotJson);
        CHECK(open("https://example.com/a?b=c").error == Error::NotJson);
        // Cut off part of the way through (a Discord message that lost its end).
        CHECK(open("{\"kind\":\"Calculate settings\",\"settings\":{\"fwac_slack\":2,").error == Error::NotJson);
        CHECK(open("[1,2,3]").error == Error::NotSettings);
        CHECK(open("{\"a\":1}").error == Error::NotSettings);
        CHECK(open("\"Calculate settings\"").error == Error::NotSettings);
        CHECK(open("{\"kind\":\"Theme\",\"settings\":{}}").error == Error::NotSettings);
        CHECK(open("{\"kind\":\"Calculate settings\"}").error == Error::NotSettings);
        CHECK(open("{\"kind\":\"Calculate settings\",\"settings\":[]}").error == Error::NotSettings);
        CHECK(open("{\"kind\":\"Calculate settings\",\"settings\":\"{}\"}").error == Error::NotSettings);
        CHECK(open("{\"kind\":1,\"settings\":{}}").error == Error::NotSettings);
        // Far too long to be settings (checked before it's parsed).
        std::string big = "{\"kind\":\"Calculate settings\",\"settings\":{\"x\":\"";
        big.append(kMaxText, 'a');
        big += "\"}}";
        CHECK(open(big).error == Error::TooLong);

        auto const ok = open(wrap("{\"fwac_slack\":3}"));
        CHECK(ok.error == Error::None);
        CHECK(ok.settings.isObject());
        CHECK(ok.settings.contains("fwac_slack"));
        // An editor's byte order mark, and spaces and lines before it.
        CHECK(open("\xEF\xBB\xBF" + wrap("{}")).error == Error::None);
        CHECK(open("\r\n  \t" + wrap("{}") + "\r\n").error == Error::None);
        // Indented the way Export to file writes it.
        auto pretty = matjson::Value::object();
        pretty["kind"] = kKind;
        pretty["format"] = kFormat;
        auto inner = matjson::Value::object();
        inner["fwac_enabled"] = true;
        pretty["settings"] = inner;
        CHECK(open(pretty.dump(4)).error == Error::None);
        CHECK(open(pretty.dump(matjson::NO_INDENTATION)).error == Error::None);
        // A later format still opens: its settings are read by key, and keys
        // this version doesn't know are skipped by the caller.
        CHECK(open("{\"kind\":\"Calculate settings\",\"format\":7,\"settings\":{}}").error == Error::None);
        // A Discord message copied whole, words around the text.
        auto const chat = open("my settings: " + wrap("{\"fwac_slack\":4}") + " have fun");
        CHECK(chat.error == Error::None && chat.settings.contains("fwac_slack"));
        CHECK(open("```json\n" + wrap("{}") + "\n```").error == Error::None);
        // Words around something that isn't settings still aren't settings.
        CHECK(open("look: {\"a\":1} ok").error == Error::NotSettings);
        CHECK(open("look: {not json} ok").error == Error::NotJson);
    }

    // Texts made to crash matjson (an independent review found them): nested
    // far too deep, or a decimal std::stod throws on (Android, macOS, iOS),
    // in the text or in the words around it. Not JSON, and no crash.
    {
        cases++;
        std::string const deep(100 * 1024, '[');
        CHECK(open(deep).error == Error::NotJson);
        CHECK(open("my settings: {\"a\":" + deep + "}").error == Error::NotJson);
        std::string nest;
        while (nest.size() < 200000)
            nest += "{\"a\":";
        CHECK(open(nest).error == Error::NotJson);
        // The braces' second read gets its own check: "{" in a string of the
        // whole text starts a deep one once the words are cut away.
        CHECK(open("a\"{\"x\":" + deep + "\"}").error == Error::NotJson);
        CHECK(open(wrap("{\"fwac_slack\":1e999}")).error == Error::NotJson);
        CHECK(open("{\"kind\":\"Calculate settings\",\"settings\":{\"fwac_slack\":1e999}}").error == Error::NotJson);
        CHECK(open(wrap("{\"fwac_lstar_target\":-1e999}")).error == Error::NotJson);
        // A whole number past 64 bits is matjson's own error: not JSON either.
        CHECK(open(wrap("{\"fwac_slack\":" + std::string(400, '9') + "}")).error == Error::NotJson);
        // A deep setting is still fine when it's only a few levels down.
        CHECK(open(wrap("{\"x\":[[[[1]]]]}")).error == Error::None);
    }

    // A switch.
    {
        cases++;
        auto const s = settingsFrom("{\"on\":true,\"off\":false,\"yes\":\"yes\",\"one\":1,\"nothing\":null}");
        bool b = false;
        CHECK(readFlag(s, "on", b) == Got::Read && b);
        CHECK(readFlag(s, "off", b) == Got::Read && !b);
        b = true;
        CHECK(readFlag(s, "missing", b) == Got::Missing && b);
        CHECK(readFlag(s, "yes", b) == Got::Unreadable && b);
        CHECK(readFlag(s, "one", b) == Got::Unreadable && b);
        CHECK(readFlag(s, "nothing", b) == Got::Unreadable && b);
    }

    // A number: whole where the setting is, clamped to its limits, refused
    // when it isn't a number, and left alone when it isn't there.
    {
        cases++;
        auto const s = settingsFrom(
            "{\"five\":5,\"fivePointZero\":5.0,\"fiveHalf\":5.5,\"text\":\"5\",\"flag\":true,\"big\":99,"
            "\"neg\":-3,\"huge\":1e300,\"quarter\":0.25,\"twoHalf\":2.5,\"list\":[1],\"obj\":{}}");
        double d = -1.0;
        CHECK(readNumber(s, "five", 0, 20, true, d) == Got::Read && d == 5.0);
        CHECK(readNumber(s, "fivePointZero", 0, 20, true, d) == Got::Read && d == 5.0);
        d = -1.0;
        CHECK(readNumber(s, "fiveHalf", 0, 20, true, d) == Got::Unreadable && d == -1.0);
        CHECK(readNumber(s, "fiveHalf", 0, 20, false, d) == Got::Read && d == 5.5);
        d = -1.0;
        CHECK(readNumber(s, "text", 0, 20, true, d) == Got::Unreadable && d == -1.0);
        CHECK(readNumber(s, "flag", 0, 20, true, d) == Got::Unreadable && d == -1.0);
        CHECK(readNumber(s, "list", 0, 20, true, d) == Got::Unreadable && d == -1.0);
        CHECK(readNumber(s, "obj", 0, 20, true, d) == Got::Unreadable && d == -1.0);
        CHECK(readNumber(s, "missing", 0, 20, true, d) == Got::Missing && d == -1.0);
        CHECK(readNumber(s, "big", 0, 20, true, d) == Got::Clamped && d == 20.0);
        CHECK(readNumber(s, "neg", 0, 20, true, d) == Got::Clamped && d == 0.0);
        CHECK(readNumber(s, "huge", 1.0, 1e9, false, d) == Got::Clamped && d == 1e9);
        CHECK(readNumber(s, "quarter", 0.0, 1.0, false, d) == Got::Read && d == 0.25);
        CHECK(readNumber(s, "twoHalf", 0.1, 2.0, false, d) == Got::Clamped && d == 2.0);
        // The edges themselves are inside.
        CHECK(readNumber(s, "five", 5, 5, true, d) == Got::Read && d == 5.0);
        // The input rate (an int64 setting, 240 to 240000 at the most).
        auto const hz = settingsFrom("{\"hz\":24000,\"low\":100}");
        CHECK(readNumber(hz, "hz", 240, 240000, true, d) == Got::Read && d == 24000.0);
        CHECK(readNumber(hz, "low", 240, 240000, true, d) == Got::Clamped && d == 240.0);
    }

    // Every setting at its minimum and at its maximum, written as exportText
    // writes it, reads back as Read: nothing counted out of range. The limits
    // are fw_settings_store.cpp's tables (kInts, kInt64s, kDoubles, kFloats).
    {
        cases++;
        struct L {
            char const* key;
            double lo, hi;
        };
        L const ints[] = {{"fwac_algorithm", 0, 1},
                          {"fwac_sweep_range", 1, 32},
                          {"fwac_max_window", 0, 65},
                          {"fwac_max_frames", 12, 2400},
                          {"fwac_slack", 0, 20},
                          {"fwac_recovery_range", 0, 20},
                          {"fwac_steer_reaction", 50, 500},
                          {"fwac_cbf_readout_threshold", 0, 20},
                          {"fwac_subframe_scan_percent", 1, 100},
                          {"fwac_tight_threshold", 0, 20},
                          {"fwac_budget_ms", 1, 100},
                          {"fwac_budget_share", 1, 90},
                          {"fwac_max_budget_ms", 1, 250},
                          {"fwac_step_batch", 1, 64},
                          {"fwac_subframe_decimals", 0, 4},
                          {"fwac_turbo_budget_ms", 1, 2000},
                          {"fwac_label_window", 0, 999},
                          {"fwac_label_test_count", 1, 100},
                          {"fwac_suggest_below", 1, 10},
                          {"fwac_suggest_z", 1, 8},
                          {"fwac_time_cap", 0, 600},
                          {"fwac_cbf_input_hz", 240, 32000000000.0}};
        L const doubles[] = {{"fwac_lstar_respawn", 0.0, 60.0},
                             {"fwac_lstar_target", 1.0, 1e9},
                             {"fwac_lstar_nerve", 0.0, 1.0},
                             {"fwac_lstar_fatigue", 0.0, 1.0},
                             {"fwac_lstar_cps", 0.0, 4.0}};
        struct FL {
            char const* key;
            float lo, hi;
        };
        FL const floats[] = {{"fwac_sound_volume", 0.f, 1.f},     {"fwac_marker_radius", 4.f, 60.f},
                             {"fwac_marker_scale", 0.1f, 2.f},    {"fwac_circle_dot", 1.f, 30.f},
                             {"fwac_circle_per_frame", 0.f, 10.f}, {"fwac_circle_max", 1.f, 120.f},
                             {"fwac_hud_scale", 0.1f, 2.f},       {"fwac_lstar_hud_scale", 0.1f, 2.f},
                             {"fwac_label_cbf", 0.f, 999.f},      {"fwac_ring_width", 0.5f, 5.f}};
        for (bool atMax : {false, true}) {
            auto s = matjson::Value::object();
            for (auto const& l : ints)
                s[l.key] = static_cast<int64_t>(atMax ? l.hi : l.lo);
            for (auto const& l : doubles)
                s[l.key] = atMax ? l.hi : l.lo;
            for (auto const& l : floats)
                s[l.key] = matjson::Value(shortFloat(atMax ? l.hi : l.lo));
            auto root = matjson::Value::object();
            root["kind"] = kKind;
            root["format"] = kFormat;
            root["settings"] = s;
            for (int indent : {matjson::NO_INDENTATION, 4}) {
                auto const o = open(root.dump(indent));
                CHECK(o.error == Error::None);
                int clamped = 0, read = 0;
                double d = 0.0;
                float f = 0.f;
                for (auto const& l : ints) {
                    auto const got = readNumber(o.settings, l.key, l.lo, l.hi, true, d);
                    clamped += got == Got::Clamped;
                    read += got == Got::Read && d == (atMax ? l.hi : l.lo);
                }
                for (auto const& l : doubles) {
                    auto const got = readNumber(o.settings, l.key, l.lo, l.hi, false, d);
                    clamped += got == Got::Clamped;
                    read += got == Got::Read && d == (atMax ? l.hi : l.lo);
                }
                for (auto const& l : floats) {
                    auto const got = readFloat(o.settings, l.key, l.lo, l.hi, f);
                    clamped += got == Got::Clamped;
                    read += got == Got::Read && f == (atMax ? l.hi : l.lo);
                }
                CHECK(clamped == 0);
                CHECK(read == static_cast<int>(std::size(ints) + std::size(doubles) + std::size(floats)));
            }
        }
        // Why floats need their own read: the double 0.1 is under the float
        // 0.1f, so a double compare calls the 0.1 minimum out of range.
        auto const s = settingsFrom("{\"tenth\":0.1,\"two\":2,\"under\":0.09,\"over\":2.0001,\"huge\":1e300,"
                                    "\"tiny\":-1e300,\"text\":\"0.5\",\"just\":" +
                                    matjson::Value(shortFloat(std::nextafter(0.1f, 0.f))).dump() + "}");
        double d = 0.0;
        CHECK(readNumber(s, "tenth", 0.1f, 2.f, false, d) == Got::Clamped);
        float f = -1.f;
        CHECK(readFloat(s, "tenth", 0.1f, 2.f, f) == Got::Read && f == 0.1f);
        CHECK(readFloat(s, "two", 0.1f, 2.f, f) == Got::Read && f == 2.f);
        // Out of range still is, and is set to the nearest limit.
        CHECK(readFloat(s, "under", 0.1f, 2.f, f) == Got::Clamped && f == 0.1f);
        CHECK(readFloat(s, "over", 0.1f, 2.f, f) == Got::Clamped && f == 2.f);
        CHECK(readFloat(s, "just", 0.1f, 2.f, f) == Got::Clamped && f == 0.1f);
        CHECK(readFloat(s, "huge", 0.1f, 2.f, f) == Got::Clamped && f == 2.f);
        CHECK(readFloat(s, "tiny", 0.1f, 2.f, f) == Got::Clamped && f == 0.1f);
        f = -1.f;
        CHECK(readFloat(s, "text", 0.1f, 2.f, f) == Got::Unreadable && f == -1.f);
        CHECK(readFloat(s, "missing", 0.1f, 2.f, f) == Got::Missing && f == -1.f);
    }

    // Advanced's speed and debug settings stay on the device, both ways: the
    // export doesn't write the keys localOnly names and an import doesn't read
    // them (left as they are, not counted as changed); countLocalOnly counts
    // them for the note. Neither copies the settings: a copy took time that
    // grows with the square of the keys.
    {
        cases++;
        // Every key exportText writes (fw_settings_store.cpp's tables, the
        // bands and Default Look's two).
        char const* const keys[] = {
            "fwac_enabled", "fwac_subframe_probe", "fwac_cbf_whole_markers", "fwac_cbf_tick_ground",
            "fwac_lstar_use_nerve", "fwac_lstar_use_fatigue", "fwac_lstar_use_cps", "fwac_subframe_bisect",
            "fwac_fast_subtick", "fwac_subframe_all", "fwac_joint_setup_sweep", "fwac_setup_across_releases", "fwac_entry_sweep",
            "fwac_show_setup_range", "fwac_mark_setup_varying", "fwac_setup_hold_modes", "fwac_show_hz",
            "fwac_analysis_visuals", "fwac_lock_camera", "fwac_hide_spawn", "fwac_leg_trail", "fwac_adaptive_budget",
            "fwac_full_range_sweep", "fwac_check_past_next", "fwac_two_player_fixes2", "fwac_ship_steering",
            "fwac_subtick_off_tick_edges", "fwac_steer_subtick_merge", "fwac_test_ship_releases",
            "fwac_test_dash_releases",
            "fwac_test_all_releases", "fwac_orb_aware_skip", "fwac_verbose", "fwac_analysis_overlay",
            "fwac_state_player_diff", "fwac_show_markers", "fwac_show_desynced", "fwac_show_timing", "fwac_show_hud",
            "fwac_play_sounds", "fwac_circle_skin", "fwac_lstar_enabled", "fwac_lstar_hud", "fwac_dependent_search",
            "fwac_suggest", "fwac_turbo", "fwac_label_releases", "fwac_algorithm", "fwac_sweep_range",
            "fwac_max_window", "fwac_max_frames", "fwac_slack", "fwac_recovery_range", "fwac_steer_reaction",
            "fwac_cbf_readout_threshold", "fwac_subframe_scan_percent", "fwac_tight_threshold", "fwac_budget_ms",
            "fwac_budget_share", "fwac_max_budget_ms", "fwac_step_batch", "fwac_subframe_decimals",
            "fwac_turbo_budget_ms", "fwac_label_window", "fwac_label_test_count", "fwac_suggest_below",
            "fwac_suggest_z", "fwac_time_cap", "fwac_cbf_input_hz", "fwac_lstar_respawn", "fwac_lstar_target",
            "fwac_lstar_nerve", "fwac_lstar_fatigue", "fwac_lstar_cps", "fwac_sound_volume", "fwac_marker_radius",
            "fwac_marker_scale", "fwac_circle_dot", "fwac_circle_per_frame", "fwac_circle_max", "fwac_hud_scale",
            "fwac_lstar_hud_scale", "fwac_label_cbf", "fwac_ring_width", "fwac_tiers", "fw_default_look",
            "fw_default_look_bells"};
        auto all = matjson::Value::object();
        int n = 0;
        for (char const* k : keys)
            all[k] = n++;
        // The reviewer's four, and the rest of the card's Speed and Debug.
        for (char const* k : {"fwac_turbo_budget_ms", "fwac_step_batch", "fwac_verbose", "fwac_state_player_diff",
                              "fwac_turbo", "fwac_adaptive_budget", "fwac_budget_share", "fwac_max_budget_ms",
                              "fwac_budget_ms", "fwac_time_cap", "fwac_analysis_overlay"})
            CHECK(localOnly(k));
        // The card's other settings travel: what the screen does during a run
        // and the Experimental counting rules.
        for (char const* k : {"fwac_analysis_visuals", "fwac_lock_camera", "fwac_hide_spawn", "fwac_leg_trail",
                              "fwac_check_past_next", "fwac_subtick_off_tick_edges", "fwac_steer_subtick_merge",
                              "fwac_two_player_fixes2", "fwac_enabled", "fwac_slack", "fwac_tiers"})
            CHECK(!localOnly(k));
        // Each key on the list is a real one (a typo would keep nothing back).
        for (char const* k : kLocalOnly)
            CHECK(all.contains(k));

        // Out: exportText skips exactly these 11 of its keys.
        int skipped = 0;
        for (char const* k : keys)
            skipped += localOnly(k);
        CHECK(skipped == static_cast<int>(std::size(kLocalOnly)));
        CHECK(countLocalOnly(all) == static_cast<int>(std::size(kLocalOnly)));

        // In: a text that has them (an older 2.0.2 build wrote them) reads them
        // as Missing, and the rest as before.
        auto root = matjson::Value::object();
        root["kind"] = kKind;
        root["format"] = kFormat;
        auto text = matjson::Value::object();
        text["fwac_turbo"] = true;
        text["fwac_turbo_budget_ms"] = 2000;
        text["fwac_step_batch"] = 64;
        text["fwac_verbose"] = true;
        text["fwac_state_player_diff"] = true;
        text["fwac_slack"] = 3;
        text["fwac_lock_camera"] = true;
        root["settings"] = text;
        auto const o = open(root.dump(matjson::NO_INDENTATION));
        CHECK(o.error == Error::None);
        CHECK(countLocalOnly(o.settings) == 5);
        // planImport skips the keys localOnly names and reads the rest.
        int skippedIn = 0;
        for (auto const& v : o.settings)
            skippedIn += v.getKey() && localOnly(*v.getKey());
        CHECK(skippedIn == 5);
        double d = 7.0;
        bool b = false;
        CHECK(!localOnly("fwac_slack") && readNumber(o.settings, "fwac_slack", 0, 20, true, d) == Got::Read && d == 3.0);
        CHECK(!localOnly("fwac_lock_camera") && readFlag(o.settings, "fwac_lock_camera", b) == Got::Read && b);
        // Counted each time one is there; nothing else counts.
        CHECK(countLocalOnly(settingsFrom("{\"fwac_verbose\":true,\"fwac_time_cap\":5}")) == 2);
        CHECK(countLocalOnly(settingsFrom("{\"fwac_verbose\":true,\"fwac_verbose\":false,\"x\":1}")) == 2);
        CHECK(countLocalOnly(settingsFrom("{\"fwac_slack\":3}")) == 0);
        CHECK(countLocalOnly(settingsFrom("{}")) == 0);

        // A pasted text of 130,000 short keys, just under the 1 MB limit (a
        // second review): read the way planImport reads it (every setting's
        // key looked up, the local-only count, a pass over every key for the
        // unknown ones) in well under a second. The copy made with matjson's
        // set() that this replaced took 50 s on a PC (2 s for 40,000 keys).
        std::string big = "{\"kind\":\"Calculate settings\",\"format\":1,\"settings\":{";
        char const sym[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
        int made = 0;
        for (int x = 0; x < 62 && made < 130000; ++x)
            for (int y = 0; y < 62 && made < 130000; ++y)
                for (int z = 0; z < 62 && made < 130000; ++z) {
                    big += made ? ",\"" : "\"";
                    big += sym[x];
                    big += sym[y];
                    big += sym[z];
                    big += "\":0";
                    made++;
                }
        big += "}}";
        CHECK(big.size() <= kMaxText);
        auto const t0 = std::chrono::steady_clock::now();
        auto const pasted = open(big);
        CHECK(pasted.error == Error::None && pasted.settings.size() == 130000);
        int found = 0, unknown = 0;
        for (char const* k : keys) {
            if (localOnly(k))
                continue;
            found += readNumber(pasted.settings, k, 0, 1, false, d) != Got::Missing;
            found += readFlag(pasted.settings, k, b) != Got::Missing;
        }
        CHECK(countLocalOnly(pasted.settings) == 0);
        for (auto const& v : pasted.settings) {
            auto const key = v.getKey();
            bool known = false;
            for (char const* k : keys)
                known = known || *key == k;
            unknown += !known;
        }
        auto const ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(found == 0 && unknown == 130000);
        CHECK(ms < 4000);
        std::printf("fwio: a pasted text of 130,000 keys read in %lld ms\n", static_cast<long long>(ms));
    }

    // Floats written short: the defaults the menu has (shim.hpp), and the
    // text they make.
    {
        cases++;
        auto text = [](float f) { return matjson::Value(shortFloat(f)).dump(matjson::NO_INDENTATION); };
        CHECK(text(0.08f) == "0.08");
        CHECK(text(0.12f) == "0.12");
        CHECK(text(0.25f) == "0.25");
        CHECK(text(1.4f) == "1.4");
        CHECK(text(2.2f) == "2.2");
        CHECK(text(0.6f) == "0.6");
        CHECK(text(0.996f) == "0.996");
        CHECK(text(0.31f) == "0.31");
        CHECK(text(0.f) == "0");
        CHECK(text(1.f) == "1");
        CHECK(text(11.f) == "11");
        CHECK(text(999.f) == "999");
        CHECK(text(0.3f) == "0.3");
        // Not a number at all: 0, so the text stays JSON.
        CHECK(shortFloat(std::nanf("")) == 0.0);
        CHECK(shortFloat(INFINITY) == 0.0);
        for (float f : {0.08f, 0.12f, 1.4f, 2.2f, 0.6f, 0.996f, 1.f, 0.f, 60.f, 0.1f, 5.f, 4.f, 120.f})
            CHECK(roundTrip(f) == f);
        CHECK(roundTrip(FLT_MIN) == FLT_MIN);
        CHECK(roundTrip(FLT_MAX) == FLT_MAX);
        CHECK(roundTrip(-0.5f) == -0.5f);
    }

    // Every float, written short and read back, is the same float. Random
    // ones over the ranges Calculate's settings and bands hold.
    {
        cases++;
        std::mt19937 rng(20261129);
        int bad = 0;
        size_t longest = 0;
        struct Range {
            float lo, hi;
        };
        for (Range r : {Range{0.f, 1.f}, Range{0.f, 10.f}, Range{0.f, 1000.f}, Range{1e-6f, 1e-3f}}) {
            std::uniform_real_distribution<float> dist(r.lo, r.hi);
            for (int i = 0; i < 50000; i++) {
                float const f = dist(rng);
                if (roundTrip(f) != f)
                    bad++;
                longest = std::max(longest, matjson::Value(shortFloat(f)).dump(matjson::NO_INDENTATION).size());
            }
        }
        CHECK(bad == 0);
        // At most 9 significant digits, a point and an exponent (a double's
        // full text runs to 17 digits and more).
        CHECK(longest <= 16);
        std::printf("fwio: 200000 random floats round-trip (%d wrong), longest %zu characters\n", bad, longest);
    }

    // A band's text, group, sound and picture (loadTiers reads each through
    // bandText): emptied when it isn't UTF-8, kept as it is when it is. A
    // sound or picture name becomes a file path, and on Windows a path made
    // from text that isn't UTF-8 throws std::system_error, which closed the
    // game (an independent review's text, below).
    {
        cases++;
        using gucci::utf8::valid;
        // UTF-8: plain, accented, CJK, an emoji, the last code point, a NUL.
        for (std::string const t : {std::string(""), std::string("Perfect"), std::string("C:\\Users\\x\\fw_1.wav"),
                                    std::string("Vid\xC3\xA9" "o.ogg"), std::string("\xE5\xAE\x8C\xE7\x92\xA7"),
                                    std::string("\xF0\x9F\x8E\xAF 1f"), std::string("\xF4\x8F\xBF\xBF")}) {
            CHECK(valid(t));
            CHECK(bandText(t) == t);
        }
        // UTF-8 with a control character: emptied. A NUL ended the path early
        // where the file was opened, so a DLL passed for a picture by its name
        // (saved.json's names only go through bandText).
        {
            using gucci::bandpath::hasControl;
            using gucci::bandpath::Kind;
            using gucci::bandpath::ofKind;
            std::string const dll("avformat-62.dll\0.png", 20);
            CHECK(ofKind(dll, Kind::Picture) && valid(dll) && hasControl(dll));
            CHECK(bandText(dll).empty() && bandFile(dll, Kind::Picture).empty());
            CHECK(bandText(std::string("a\0b", 3)).empty());
            for (int c = 0; c < 0x100; ++c) {
                std::string const t = std::string("bands/a") + static_cast<char>(c) + "b.ogg";
                bool const control = c < 0x20 || c == 0x7F;
                CHECK(hasControl(t) == control);
                if (c < 0x80)
                    CHECK(bandText(t) == (control ? std::string() : t));
            }
        }
        // Which band sounds play from their file, not decoded whole first.
        {
            using gucci::bandpath::playsFromFile;
            CHECK(!playsFromFile(1, 100) && !playsFromFile(500, 88'200) && !playsFromFile(30'000, 5'292'000));
            CHECK(playsFromFile(30'001, 5'292'176) && playsFromFile(8'000'000, 1'411'200'000));
            CHECK(playsFromFile(10'000, (std::uint64_t{16} << 20) + 1) && !playsFromFile(10'000, std::uint64_t{16} << 20));
            CHECK(playsFromFile(0, 0));
        }
        // Not UTF-8: lone surrogates (what matjson makes of the escape for
        // one), a cut-off character, stray continuation bytes, overlong
        // forms, past U+10FFFF, and the byte an ANSI editor writes for an
        // accent.
        for (std::string const t : {std::string("\xED\xB0\x80"), std::string("\xED\xA0\x80"),
                                    std::string("\xED\xBF\xBF"), std::string("ab\xC3"), std::string("\xE2\x82"),
                                    std::string("\x80"), std::string("x\xBFy"), std::string("\xC0\x80"),
                                    std::string("\xC1\xBF"), std::string("\xE0\x80\x80"),
                                    std::string("\xF0\x80\x80\x80"), std::string("\xF4\x90\x80\x80"),
                                    std::string("\xF5\x80\x80\x80"), std::string("\xFF"),
                                    std::string("Vid\xE9" "o.ogg")}) {
            CHECK(!valid(t));
            CHECK(bandText(t).empty());
        }
        // The review's text, pasted: it opens, and the band's sound and
        // picture come out of matjson as ED B0 80.
        auto const pasted =
            open("{\"kind\":\"Calculate settings\",\"settings\":{\"fwac_tiers\":[{\"min\":0,\"max\":999,"
                 "\"audio\":\"\\udc00\",\"image\":\"\\udc00\",\"text\":\"\\udc00 ok\",\"group\":\"\\ud83c\\udfaf\"}]}}");
        CHECK(pasted.error == Error::None);
        auto const& band = pasted.settings["fwac_tiers"][0];
        std::string const audio = band["audio"].asString().unwrapOr("?");
        CHECK(audio == "\xED\xB0\x80");
        CHECK(band["image"].asString().unwrapOr("?") == "\xED\xB0\x80");
        CHECK(bandText(audio).empty());
        CHECK(bandText(band["image"].asString().unwrapOr("?")).empty());
        CHECK(bandText(band["text"].asString().unwrapOr("?")).empty());
        // A whole pair is an emoji: kept.
        CHECK(bandText(band["group"].asString().unwrapOr("?")) == "\xF0\x9F\x8E\xAF");
#if defined(_WIN32)
        // What that did before: the path throws (MultiByteToWideChar refuses
        // the text). After bandText, no path is made from it, and a name
        // that passes makes one without a throw.
        bool threw = false;
        try {
            std::filesystem::path const p(std::u8string(audio.begin(), audio.end()));
        } catch (std::system_error const&) {
            threw = true;
        }
        CHECK(threw);
        bool fine = true;
        for (std::string const t : {std::string("Vid\xC3\xA9" "o.ogg"), std::string("\xF0\x9F\x8E\xAF.png"),
                                    std::string("C:\\Users\\x\\fw_1.wav")}) {
            try {
                std::string const kept = bandText(t);
                std::filesystem::path const p(std::u8string(kept.begin(), kept.end()));
                fine = fine && !p.empty();
            } catch (std::system_error const&) {
                fine = false;
            }
        }
        CHECK(fine);
#endif
        // utf8::cut (a band's legend group is cut to 40 bytes) never splits
        // a character, so what it cuts stays UTF-8.
        auto cut = [](std::string s, std::size_t n) {
            gucci::utf8::cut(s, n);
            return s;
        };
        std::string const e = "abcd\xC3\xA9";  // "abcde" with an accent: 6 bytes
        CHECK(cut(e, 6) == e && cut(e, 100) == e);
        CHECK(cut(e, 5) == "abcd");
        CHECK(cut(e, 4) == "abcd");
        CHECK(cut("\xF0\x9F\x8E\xAF\xF0\x9F\x8E\xAF", 7) == "\xF0\x9F\x8E\xAF");
        CHECK(cut("\xF0\x9F\x8E\xAF", 3).empty());
        CHECK(cut("abc", 0).empty());
        std::string group;
        for (int i = 0; i < 20; i++)
            group += "\xE5\xAE\x8C";  // 60 bytes of 3-byte characters
        CHECK(cut(group, 40).size() == 39 && valid(cut(group, 40)));
    }

    // How many bands a text brings (bandList, which loadTiers reads them
    // with): 1 to kMaxBands from a settings text, any number from saved.json.
    // An independent review's text, 349,000 empty bands under the 1 MB limit,
    // brings none, and reading it is quick.
    {
        cases++;
        auto bands = [](std::size_t n) {
            std::string t = "[";
            for (std::size_t i = 0; i < n; i++)
                t += i ? ",{}" : "{}";
            return t + "]";
        };
        CHECK(kMaxBands >= 64);  // a band pack's 64 always fit
        auto const one = bandList(bands(1), kMaxBands);
        CHECK(one && one->size() == 1);
        auto const at = bandList(bands(kMaxBands), kMaxBands);
        CHECK(at && at->size() == kMaxBands);
        CHECK(!bandList(bands(kMaxBands + 1), kMaxBands));
        // saved.json's, read with no limit.
        auto const many = bandList(bands(kMaxBands + 1), static_cast<std::size_t>(-1));
        CHECK(many && many->size() == kMaxBands + 1);
        // Not a list of bands at all.
        for (char const* t : {"[]", "{}", "{\"a\":1}", "7", "\"[{}]\"", "", "not json", "[{}", "[[[[[[[[[["})
            CHECK(!bandList(t, kMaxBands));
        std::string const deep = std::string(100000, '[') + std::string(100000, ']');
        CHECK(!bandList(deep, static_cast<std::size_t>(-1)));

        // The review's text, pasted whole.
        std::string pasted = "{\"kind\":\"Calculate settings\",\"settings\":{\"fwac_tiers\":[{}";
        std::size_t n = 1;
        while (pasted.size() + 8 < kMaxText) {
            pasted += ",{}";
            n++;
        }
        pasted += "]}}";
        CHECK(pasted.size() <= kMaxText && n > 340000);
        auto const t0 = std::chrono::steady_clock::now();
        auto const opened = open(pasted);
        CHECK(opened.error == Error::None);
        auto const& list = opened.settings["fwac_tiers"];
        CHECK(list.isArray() && list.size() == n);
        // planImport counts a list before it writes it out for loadTiers, and
        // loadTiers' own read refuses it too.
        CHECK(list.size() > kMaxBands);
        CHECK(!bandList(list.dump(matjson::NO_INDENTATION), kMaxBands));
        auto const ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(ms < 4000);
        std::printf("fwio: a pasted text of %zu bands opened and refused in %lld ms\n", n, static_cast<long long>(ms));

        // A label of a million characters is cut to kMaxBandLabel bytes
        // (clampTier), where a character starts.
        std::string label;
        while (label.size() < (std::size_t{1} << 20))
            label += "ok \xF0\x9F\x8E\xAF ";
        gucci::utf8::cut(label, kMaxBandLabel);
        CHECK(label.size() <= kMaxBandLabel && label.size() + 4 > kMaxBandLabel && gucci::utf8::valid(label));
    }

    // A band's sound and picture from a settings text (loadTiers reads each
    // through bandFile): kept only when it names a file in the mod's own
    // folders (tools/band_path.hpp). An independent review found that a
    // pasted text could name any path, a network one included, and on
    // Windows the mod opened \\host\share\a.png as it was, each time a marker
    // was drawn or a sound played. And networkOrDevice, which the mod checks
    // before it opens any band's file, whatever saved.json says.
    {
        cases++;
        using gucci::bandpath::inModFolders;
        using gucci::bandpath::Kind;
        using gucci::bandpath::networkOrDevice;
        using gucci::bandpath::ofKind;
        // Left out of an import: network and device paths in both slash styles
        // (and mixed), drives (C:\x, C:x), the root of a drive or a phone, a
        // climb out of the folder, names Windows opens as something else
        // (devices, a dot or a space at the end), empty names between
        // slashes, control characters, a NUL, text that isn't UTF-8, and a
        // name far longer than any file's.
        std::vector<std::string> const refused = {
            "\\\\host\\share\\a.png", "//host/share/a.png", "\\/host/share/a.png", "/\\host\\share\\a.png",
            "\\\\host\\share", "\\\\host", "\\\\", "//", "\\\\?\\UNC\\host\\share\\a.png", "//?/UNC/host/share/a.png",
            "\\\\.\\UNC\\host\\share\\a.png", "\\\\?\\GLOBALROOT\\Device\\Mup\\host\\share\\a.png", "\\\\?\\C:\\x.png",
            "\\\\.\\COM1", "\\\\.\\pipe\\x", "\\??\\UNC\\host\\share\\a.png", "/??/UNC/host/share/a.png", "\\??\\C:\\x",
            "C:\\x", "C:\\Users\\x\\fw_1.wav", "C:/x.png", "C:x", "c:x.ogg", "Z:\\share\\a.ogg", "C:", "/etc/x",
            "/x.png", "\\x.png", "/storage/emulated/0/a.ogg", "../x", "..\\x", "..", ".", "...", "bands/../../x",
            "bands\\..\\..\\x", "bands/..", "bands/./x.png", "bands/.../x.png", "bands/.. /x.png", "bands/ ../x.png",
            ".hidden.png", "bands/", "bands//x.png", "bands\\\\x.png", "bands/x.png.", "bands/x.png ", " x.png",
            "bands/x.png:stream", "x.png::$DATA", "CON", "con.ogg", "NUL", "nul .png", "bands/NUL.png", "AUX.mp3",
            "PRN", "COM1", "COM1.wav", "com9.ogg", "COM0", "lpt1.png", "LPT0.png", "COM\xC2\xB9.ogg", "LPT\xC2\xB3",
            "CONIN$", "conout$.png", "bands/CON/x.png", "CON.", std::string("a\0b.png", 7),
            std::string("..\0x.png", 8), "a\tb.png", "x\x7F.png", "bands/\n.png", "\xED\xB0\x80", "Vid\xE9o.ogg",
            "bands/\xED\xB0\x80.png", std::string(1021, 'a') + ".ogg"};
        for (auto const& t : refused) {
            CHECK(!inModFolders(t));
            CHECK(bandFile(t, Kind::Sound).empty() && bandFile(t, Kind::Picture).empty());
        }
        // Kept by inModFolders (where a name points): what the mod writes and
        // offers (Choose a sound and Import folder: bands/x; a sound pack:
        // bands/<pack>/x; All Brrr's and the bells' bundled names; the clips
        // for each window), names in other languages, either slash between
        // folders, and names that only look like a device's. An import keeps
        // one only when it's also named as the mod names a band's file (in
        // bands/, or one of its own band sounds byte for byte: modsOwnName, a
        // later case checks that rule) and is the kind of file its extension
        // says (ofKind, a later case too): x.png and CONSOLE.ogg point into
        // the mod's folders but are no name the mod gives a band's file.
        std::vector<std::string> const kept = {
            "fw_default.mp3", "fw_1.wav", "fw_5_6.wav", "fw_9_12.wav", "3f SFX.mp3", "bands/ding.ogg", "bands/x.png",
            "bands/My Pack/ding (2).ogg", "bands/My Pack (2)/a.wav", "bands\\My Pack\\ding.ogg", "bands/Vid\xC3\xA9o.ogg",
            "bands/\xE5\xAE\x8C\xE7\x92\xA7.png", "bands/\xF0\x9F\x8E\xAF.png", "fw_assets/star.png", "a.b.c.ogg",
            "x.png", "CONSOLE.ogg", "console", "COM10.ogg", "comet.png", "nullish.png", "LPT.png", "auxiliary.wav",
            "CON_1.ogg", "bands/a b/c d.ogg", std::string(1020, 'a') + ".ogg"};
        for (auto const& t : kept) {
            CHECK(inModFolders(t));
            for (Kind const kind : {Kind::Sound, Kind::Picture})
                CHECK(bandFile(t, kind) == (ofKind(t, kind) && ownBandName(t, kind) ? t : std::string()));
        }
        // No sound or picture stays none: the band's own default.
        CHECK(bandFile("", Kind::Sound).empty() && bandFile("", Kind::Picture).empty());

        // Never opened, whatever saved.json says: every root name a Windows
        // path has but a drive's.
        for (char const* t : {"\\\\host\\share\\a.png", "//host/share/a.png", "\\/host", "/\\host", "\\\\host", "\\\\",
                              "//", "\\\\?\\UNC\\host\\share\\a.png", "//?/UNC/host/share", "\\\\.\\UNC\\host\\share",
                              "\\\\?\\C:\\x.png", "\\\\.\\COM1", "\\??\\UNC\\host\\share\\a.png", "/??/x"})
            CHECK(networkOrDevice(t));
        // Still opened: the paths the band editor took before (a drive's, the
        // root of a Mac's or a phone's), relative ones, and names that only
        // start like one.
        for (char const* t : {"", "C:\\Users\\x\\fw_1.wav", "C:/Users/x/a.png", "C:x.png", "Z:\\a.ogg", "\\x.png",
                              "/x.png", "/storage/emulated/0/a.ogg", "/Users/x/a.png", "bands/x.png", "fw_default.mp3",
                              "\\?x", "\\??x", "\\??", "?\\\\host", " \\\\host", "a\\\\host"})
            CHECK(!networkOrDevice(t));

        // A shared render preset: what each box may not take from it.
        using gucci::bandpath::presetReachesOut;
        for (char const* t : {"\\\\host\\share", "//host/share", "http://host/x", "http:host/x", "HTTP:/host", "tcp:host:1",
                              "file://host/x", "C:\\x\\http://host", "\\\\?\\C:\\x", "h:t:x"})
            CHECK(presetReachesOut("render_output_folder", t));
        for (char const* t : {"", "C:\\Users\\x\\Videos", "d:/renders", "/Users/x/Movies", "renders", "C:"})
            CHECK(!presetReachesOut("render_output_folder", t));
        for (char const* t : {"-stats //host/x", "-stats /'/host'/x", "-x264-params stats=\\\\host\\x", "-stats C:\\x.log",
                              "-x264-params stats='/''/host/x'"})
            CHECK(presetReachesOut("render_video_args", t));
        for (char const* t : {"", "-preset ultrafast -qp 0", "-crf 18 -threads 12 -tune film",
                              "-vf colorspace=all=bt709:iall=bt470bg:fast=1", "-x264-params keyint=60:ref=4"})
            CHECK(!presetReachesOut("render_video_args", t));
        CHECK(presetReachesOut("render_intro_font", "\\\\host\\share\\x.ttf"));
        CHECK(!presetReachesOut("render_intro_font", "C:\\Windows\\Fonts\\x.ttf"));
        CHECK(!presetReachesOut("render_intro_note", "http://a.b, 50/50: ok"));

        // The review's texts, pasted: a band's sound and picture come out of
        // matjson as the network path in either slash style, as a list and as
        // the one string saved.json holds (planImport reads both), and
        // bandFile leaves them out; a pack's file and a bundled name in the
        // same text stay.
        for (std::string const text : {
                 std::string(R"({"kind":"Calculate settings","settings":{"fwac_tiers":[{"min":0,"max":999,)"
                             R"("audio":"\\\\host\\share\\a.png","image":"\\\\host\\share\\a.png"}]}})"),
                 std::string(R"({"kind":"Calculate settings","settings":{"fwac_tiers":[{"min":0,"max":999,)"
                             R"("audio":"//host/share/a.png","image":"//host/share/a.png"}]}})"),
                 std::string(R"({"kind":"Calculate settings","settings":{"fwac_tiers":)"
                             R"("[{\"audio\":\"\\\\\\\\host\\\\share\\\\a.png\",\"image\":\"//host/share/a.png\"}]"}})"),
             }) {
            auto const o = open(text);
            CHECK(o.error == Error::None);
            auto const& v = o.settings["fwac_tiers"];
            auto const list = v.isArray() ? std::optional<matjson::Value>(v)
                                          : bandList(v.asString().unwrapOr(""), kMaxBands);
            CHECK(list && list->size() == 1);
            if (!list || list->size() != 1)
                continue;
            auto const audio = (*list)[0]["audio"].asString().unwrapOr("?");
            auto const image = (*list)[0]["image"].asString().unwrapOr("?");
            CHECK(audio == "\\\\host\\share\\a.png" || audio == "//host/share/a.png");
            CHECK(image == "\\\\host\\share\\a.png" || image == "//host/share/a.png");
            CHECK(networkOrDevice(audio) && networkOrDevice(image));
            CHECK(bandFile(audio, Kind::Sound).empty() && bandFile(image, Kind::Picture).empty());
            CHECK(bandFile(image, Kind::Sound).empty() && bandFile(audio, Kind::Picture).empty());
        }
        auto const own = open(R"({"kind":"Calculate settings","settings":{"fwac_tiers":[)"
                              R"({"audio":"bands/My Pack/ding.ogg","image":"bands/x.png"},{"audio":"fw_default.mp3"}]}})");
        CHECK(own.error == Error::None);
        CHECK(bandFile(own.settings["fwac_tiers"][0]["audio"].asString().unwrapOr("?"), Kind::Sound) ==
              "bands/My Pack/ding.ogg");
        CHECK(bandFile(own.settings["fwac_tiers"][0]["image"].asString().unwrapOr("?"), Kind::Picture) ==
              "bands/x.png");
        CHECK(bandFile(own.settings["fwac_tiers"][1]["audio"].asString().unwrapOr("?"), Kind::Sound) ==
              "fw_default.mp3");

        // Every name above through a text and back: JSON keeps each one byte
        // for byte, so the rule sees what the import reads.
        {
            auto bandsOut = matjson::Value::array();
            for (auto const* group : {&refused, &kept})
                for (auto const& t : *group) {
                    auto b = matjson::Value::object();
                    b["audio"] = t;
                    bandsOut.push(b);
                }
            auto s = matjson::Value::object();
            s["fwac_tiers"] = bandsOut;
            auto root = matjson::Value::object();
            root["kind"] = kKind;
            root["format"] = kFormat;
            root["settings"] = s;
            auto const o = open(root.dump(matjson::NO_INDENTATION));
            CHECK(o.error == Error::None);
            auto const& back = o.settings["fwac_tiers"];
            CHECK(back.isArray() && back.size() == refused.size() + kept.size());
            std::size_t i = 0;
            bool same = true, ruled = true;
            for (auto const* group : {&refused, &kept})
                for (auto const& t : *group) {
                    auto const got = back[i++]["audio"].asString().unwrapOr("?");
                    same = same && got == t;
                    for (Kind const kind : {Kind::Sound, Kind::Picture})
                        ruled = ruled && bandFile(got, kind) == (group == &kept && ofKind(t, kind) && ownBandName(t, kind)
                                                                     ? t
                                                                     : std::string());
                }
            CHECK(same && ruled);
        }

#if defined(_WIN32)
        // On Windows, in std::filesystem's own terms (it splits paths as
        // Windows does, either slash): what the mod did before (any root name
        // but a drive's makes a path absolute there, so each of these was
        // opened as it was, and joined to a folder it's still itself), and
        // that what inModFolders keeps has no root name (no drive, no \\host,
        // no \\?\) and no root directory, no . or .., and stays inside the
        // folder it's joined to; and that a path whose root name isn't a
        // drive's is one networkOrDevice refuses. Then the same over 300,000
        // random names made of the characters that matter.
        auto pathOf = [](std::string const& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); };
        CHECK(pathOf("\\\\host\\share\\a.png").is_absolute());
        CHECK(pathOf("//host/share/a.png").is_absolute());
        CHECK(pathOf("\\\\?\\UNC\\host\\share\\a.png").is_absolute());
        CHECK(pathOf("\\\\host").is_absolute() && pathOf("\\??\\UNC\\host\\share").is_absolute());
        CHECK((pathOf("C:\\cfg") / pathOf("\\\\host\\share\\a.png")).native() == L"\\\\host\\share\\a.png");
        std::filesystem::path const folder = L"C:\\cfg\\nigelx1.guccibot";
        auto inside = [&](std::filesystem::path const& p) {
            if (p.has_root_name() || p.has_root_directory())
                return false;
            for (auto const& part : p)
                if (part == L"." || part == L"..")
                    return false;
            std::wstring const joined = (folder / p).lexically_normal().native();
            return joined.size() > folder.native().size() + 1 && joined.starts_with(folder.native() + L"\\");
        };
        auto driveOnly = [](std::filesystem::path const& p) {
            auto const r = p.root_name().native();
            return r.empty() || (r.size() == 2 && r[1] == L':');
        };
        for (auto const& t : kept)
            CHECK(inside(pathOf(t)));
        for (auto const& t : refused)
            if (gucci::utf8::valid(t))
                CHECK(driveOnly(pathOf(t)) || networkOrDevice(t));
        std::mt19937 rng(20261129);
        char const alphabet[] = {'a', 'b', '.', '.', ' ', '/', '\\', '/', '\\', ':', '?', 'C', 'O', 'N', 'u', 'l', '1', '$'};
        std::uniform_int_distribution<int> len(0, 10), pick(0, static_cast<int>(sizeof alphabet) - 1);
        int keptRandom = 0, badKept = 0, badRoot = 0;
        for (int n = 0; n < 300000; n++) {
            std::string s(static_cast<std::size_t>(len(rng)), ' ');
            for (auto& c : s)
                c = alphabet[pick(rng)];
            auto const p = pathOf(s);
            if (inModFolders(s)) {
                keptRandom++;
                badKept += !inside(p);
            }
            badRoot += !driveOnly(p) && !networkOrDevice(s);
        }
        CHECK(badKept == 0 && badRoot == 0 && keptRandom > 1000);
        std::printf("fwio: 300000 random names: %d kept, %d kept that std::filesystem roots or climbs, %d with a "
                    "network or device root not refused\n",
                    keptRandom, badKept, badRoot);
#endif
    }

    // The bells older builds saved as a full path into the save folder's
    // fw_assets, in every band (every save on the PC this was written on
    // has its 7 bands so): a settings text names each by its own name
    // (sharedName: Copy settings writes it so, planImport compares the bands
    // so), and an import keeps that name (bandFile). Found by an independent
    // review: an import left those paths out, so on such a save Copy settings
    // then Paste settings of unchanged settings emptied every band's sound.
    {
        cases++;
        using gucci::bandpath::inModFolders;
        using gucci::bandpath::kBells;
        using gucci::bandpath::Kind;
        using gucci::bandpath::ofKind;
        using gucci::bandpath::sharedName;
        // The list is the mod's own: resources/fw_assets holds these wavs and
        // no others (run from the repo root, as run_tests.bat does).
        {
            std::vector<std::string> found;
            std::error_code ec;
            for (std::filesystem::directory_iterator it("resources/fw_assets", ec), end; !ec && it != end;
                 it.increment(ec))
                if (it->path().extension() == ".wav")
                    found.push_back(it->path().filename().string());
            CHECK(!ec);
            std::vector<std::string> bells(std::begin(kBells), std::end(kBells));
            std::sort(found.begin(), found.end());
            std::sort(bells.begin(), bells.end());
            CHECK(found == bells);
            if (found != bells)
                std::printf("fwio: resources/fw_assets has %zu wavs, kBells %zu (run from the repo root)\n",
                            found.size(), bells.size());
        }
        // Each bell in a save folder's fw_assets: on Windows as older builds
        // wrote it (backslashes), with forward slashes and mixed; another
        // drive; a Mac, an Android phone, an iPhone; the top of a drive.
        std::vector<std::string> const folders = {
            "C:\\Users\\Player\\AppData\\Local\\GeometryDash\\geode\\mods\\nigelx1.guccibot\\fw_assets\\",
            "C:/Users/Player/AppData/Local/GeometryDash/geode/mods/nigelx1.guccibot/fw_assets/",
            "C:\\Users\\Player\\AppData\\Local\\GeometryDash/geode/mods/nigelx1.guccibot\\fw_assets/",
            "d:\\Games\\GD\\fw_assets\\",
            "/Users/player/Library/Application Support/GeometryDash/geode/mods/nigelx1.guccibot/fw_assets/",
            "/data/user/0/com.geode.launcher/files/save/geode/mods/nigelx1.guccibot/fw_assets/",
            "/var/mobile/Containers/Data/Application/0A1B2C3D/Library/Application Support/GeometryDash/geode/mods/"
            "nigelx1.guccibot/fw_assets/",
            "\\fw_assets\\", "/fw_assets/", "C:\\fw_assets\\"};
        for (std::string_view const bell : kBells) {
            CHECK(inModFolders(bell));
            CHECK(sharedName(bell) == bell && bandFile(std::string(bell), Kind::Sound) == bell);
            CHECK(bandFile(std::string(bell), Kind::Picture).empty());
            for (auto const& folder : folders) {
                std::string const saved = folder + std::string(bell);
                CHECK(sharedName(saved) == bell);
                CHECK(bandFile(saved, Kind::Sound) == bell && bandFile(saved, Kind::Picture).empty());
            }
        }
        // Not a bell in a save folder's fw_assets, so as they are: another
        // file in fw_assets or one only named like a bell, another folder,
        // the letters in another case, a network or device path. These are
        // full paths, so an import still leaves them out.
        std::string const save = "C:\\Users\\Player\\AppData\\Local\\GeometryDash\\geode\\mods\\nigelx1.guccibot\\";
        for (std::string const t : {
                 save + "fw_assets\\star.png", save + "fw_assets\\fw_10.wav", save + "fw_assets\\fw_1.wav.bak",
                 save + "fw_assets\\fw_1.wav ", save + "fw_assets\\fw_1.ogg", save + "fw_assets\\fw_5.wav",
                 save + "fw_assets\\FW_1.WAV", save + "FW_ASSETS\\fw_1.wav", save + "fw_assets\\sub\\fw_1.wav",
                 save + "fw_assets2\\fw_1.wav", save + "my_fw_assets\\fw_1.wav", save + "fw_assets \\fw_1.wav",
                 save + "fw_assets\\", save + "fw_assets", save + "fw_1.wav", save + "fw_assets\\fw_1.wav\\",
                 std::string("C:\\Users\\x\\fw_1.wav"), std::string("1:\\fw_assets\\fw_1.wav"),
                 std::string("\\\\host\\share\\fw_assets\\fw_1.wav"), std::string("//host/share/fw_assets/fw_1.wav"),
                 std::string("\\/host/fw_assets/fw_1.wav"), std::string("\\\\?\\C:\\GD\\fw_assets\\fw_1.wav"),
                 std::string("\\\\.\\C:\\GD\\fw_assets\\fw_1.wav"), std::string("\\??\\C:\\GD\\fw_assets\\fw_1.wav"),
                 std::string("/"), std::string("C:\\"), std::string("C:/")}) {
            CHECK(sharedName(t) == t);
            CHECK(bandFile(t, Kind::Sound).empty() && bandFile(t, Kind::Picture).empty());
        }
        // And names that aren't full paths, so not a save folder's: as they
        // are, which an import keeps or leaves out by its other rules
        // (inModFolders, modsOwnName, ofKind). A relative fw_assets/fw_1.wav
        // is no name the mod gives a band's file, so it's left out; the bell
        // by its own name and a file in bands/ stay.
        for (std::string const t : {"", "fw_default.mp3", "bands/fw_1.wav", "fw_assets/fw_1.wav", "fw_assets\\fw_9_12.wav",
                                    "bands/My Pack/fw_assets/fw_1.wav", "C:fw_assets\\fw_1.wav"}) {
            CHECK(sharedName(t) == t);
            CHECK(bandFile(t, Kind::Sound) ==
                  (inModFolders(t) && ofKind(t, Kind::Sound) && ownBandName(t, Kind::Sound) ? t : std::string()));
        }
        CHECK(bandFile("fw_assets/fw_1.wav", Kind::Sound).empty() && bandFile("fw_1.wav", Kind::Sound) == "fw_1.wav");
        CHECK(bandFile("bands/My Pack/fw_assets/fw_1.wav", Kind::Sound) == "bands/My Pack/fw_assets/fw_1.wav");

        // Such a save's seven bands through Copy settings and Paste settings:
        // saved.json's string as older builds wrote it, each band's files
        // named as exportText names them (sharedName), the text read the way
        // planImport reads it (open, bandList, bandFile), then compared as
        // planImport compares (sharedName of the saved ones): the same, so
        // nothing changes. The text has no folder in it, so no user name.
        std::string savedBands = "[";
        for (std::size_t i = 0; i < std::size(kBells); i++)
            savedBands += std::string(i ? "," : "") + "{\"id\":" + std::to_string(i + 1) +
                          ",\"text\":\"\",\"audio\":\"" + "C:\\\\Users\\\\Player\\\\AppData\\\\Local\\\\GeometryDash" +
                          "\\\\geode\\\\mods\\\\nigelx1.guccibot\\\\fw_assets\\\\" + std::string(kBells[i]) +
                          "\",\"image\":\"\"}";
        savedBands += "]";
        auto const saved = bandList(savedBands, static_cast<std::size_t>(-1));
        CHECK(saved && saved->size() == std::size(kBells));
        if (saved && saved->size() == std::size(kBells)) {
            auto exported = matjson::Value::array();
            for (auto const& b : *saved) {
                auto e = b;
                e["audio"] = sharedName(b["audio"].asString().unwrapOr("?"));
                e["image"] = sharedName(b["image"].asString().unwrapOr("?"));
                exported.push(e);
            }
            auto s = matjson::Value::object();
            s["fwac_tiers"] = exported;
            auto root = matjson::Value::object();
            root["kind"] = kKind;
            root["format"] = kFormat;
            root["settings"] = s;
            std::string const text = root.dump(4);
            CHECK(text.find("Player") == std::string::npos && text.find("fw_assets") == std::string::npos);
            auto const o = open(text);
            CHECK(o.error == Error::None);
            auto const list = bandList(o.settings["fwac_tiers"].dump(matjson::NO_INDENTATION), kMaxBands);
            CHECK(list && list->size() == saved->size());
            bool same = list && list->size() == saved->size();
            for (std::size_t i = 0; same && i < saved->size(); i++) {
                auto const audio = bandFile((*list)[i]["audio"].asString().unwrapOr("?"), Kind::Sound);
                auto const image = bandFile((*list)[i]["image"].asString().unwrapOr("?"), Kind::Picture);
                same = audio == std::string(kBells[i]) &&
                       audio == sharedName((*saved)[i]["audio"].asString().unwrapOr("")) && image.empty() &&
                       image == sharedName((*saved)[i]["image"].asString().unwrapOr(""));
            }
            CHECK(same);
        }
    }

    // A band's picture must be a picture and its sound a sound (ofKind: an
    // ogg, mp3 or wav; a png or jpg; as the band editor's pickers take them),
    // so a settings text can't make any other file in the mod's folders a
    // band's sound or picture (bandFile), and the mod opens no other file,
    // and none over 32 MB, as one (ofKind and openable, where each file is
    // opened). Found by an independent review: a text could set a band's
    // picture to the mod's own avcodec-62.dll (106 MB), avfilter-11.dll
    // (90 MB) or jmf_showcase.mp4 (62 MB), which cocos read whole, found no
    // picture in, and read again at every marker; or to a sound pack's file
    // (bands/<pack>/x.ogg), so anyone's bytes reached the picture loader.
    {
        cases++;
        using gucci::bandpath::extensionOf;
        using gucci::bandpath::inModFolders;
        using gucci::bandpath::Kind;
        using gucci::bandpath::kMaxFileBytes;
        using gucci::bandpath::ofKind;
        using gucci::bandpath::openable;
        auto const sound = [](std::string const& t) { return bandFile(t, Kind::Sound); };
        auto const picture = [](std::string const& t) { return bandFile(t, Kind::Picture); };
        auto const pathOf = [](std::string const& s) {
            return std::filesystem::path(std::u8string(s.begin(), s.end()));
        };
        // The pickers' own rule before this change (ui/band_files.cpp's
        // soundExt and imageExt): std::filesystem's extension, lowercased, in
        // the list. The import must keep exactly what they take.
        auto const lowerExt = [&](std::string const& s) {
            auto const u = pathOf(s).extension().u8string();
            std::string e(u.begin(), u.end());
            for (auto& c : e)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return e;
        };
        auto const pickerSound = [&](std::string const& s) {
            auto const e = lowerExt(s);
            return e == ".ogg" || e == ".mp3" || e == ".wav";
        };
        auto const pickerPicture = [&](std::string const& s) {
            auto const e = lowerExt(s);
            return e == ".png" || e == ".jpg" || e == ".jpeg";
        };

        // The review's files and the rest of the mod's own that aren't a
        // sound or a picture, by the names a text would give them: each in the
        // mod's folders (inModFolders keeps it), and neither.
        for (std::string const t : {"avcodec-62.dll", "avfilter-11.dll", "avformat-62.dll", "jmf_showcase.mp4",
                                    "ffmpeg_libs/avcodec-62.dll", "libavcodec.62.dylib", "jupiter_my_favourite.gdr",
                                    "pilot.gbnn", "Roboto-Bold.ttf", "bands/x.exe", "bands/x.zip", "bands/x.json"}) {
            CHECK(inModFolders(t));
            CHECK(sound(t).empty() && picture(t).empty());
        }
        // A sound is never a picture (a sound pack's files are all sounds),
        // and a picture never a sound.
        for (std::string const t : {"bands/My Pack/x.ogg", "bands/x.ogg", "bands/x.mp3", "bands/x.wav",
                                    "bands\\My Pack (2)\\ding.ogg", "fw_default.mp3", "fw_1.wav", "3f SFX.mp3"}) {
            CHECK(sound(t) == t);
            CHECK(picture(t).empty());
        }
        for (std::string const t : {"bands/x.png", "bands/x.jpg", "bands/x.jpeg", "bands/My Pack/x.png",
                                    "bands\\My Pack\\x.jpg", "bands/logo.png"}) {
            CHECK(picture(t) == t);
            CHECK(sound(t).empty());
        }
        // In any case, as the pickers take them.
        for (std::string const t : {"bands/X.PNG", "bands/x.Jpg", "bands/x.JPEG", "bands/x.pNg"}) {
            CHECK(picture(t) == t);
            CHECK(sound(t).empty());
        }
        for (std::string const t : {"bands/X.OGG", "bands/x.Mp3", "bands/x.WAV", "bands/My Pack/Ding.OGG"}) {
            CHECK(sound(t) == t);
            CHECK(picture(t).empty());
        }
        // Two extensions: the last one is the file's, as std::filesystem (and
        // so the picker) says. x.png.dll is a DLL.
        for (std::string const t : {"bands/x.png.dll", "bands/x.ogg.exe", "bands/x.png.mp4", "bands/x.jpg.zip",
                                    "bands/x.wav.txt", "bands/x.mp3.bak", "bands/x.png.ogg.dll", "avcodec-62.dll.bak"})
            CHECK(sound(t).empty() && picture(t).empty());
        CHECK(picture("bands/x.ogg.png") == "bands/x.ogg.png" && sound("bands/x.ogg.png").empty());
        CHECK(sound("bands/x.png.ogg") == "bands/x.png.ogg" && picture("bands/x.png.ogg").empty());
        // No extension, or one only like a sound's or a picture's: other
        // kinds FMOD or cocos might read (flac, webp, gif, ...) included.
        for (std::string const t :
             {"bands/x", "avcodec-62", "png", "ogg", "bands/png", "bands/ogg", "bands/x.png/x", "bands.png/x",
              "bands/a.ogg/x", "bands/x.pngx", "bands/x.png2", "bands/x.jpe", "bands/x.jfif", "bands/x.webp",
              "bands/x.gif", "bands/x.bmp", "bands/x.tif", "bands/x.svg", "bands/x.flac", "bands/x.aiff",
              "bands/x.m4a", "bands/x.opus", "bands/x.oga", "bands/x.wma", "bands/x.mid", "bands/x.og", "bands/x.mp",
              "bands/x.wa", "bands/x_png", "bands/xpng", "bands/x.p.n.g", "bands/x.\xC2\xADpng", "bands/x.\xEF\xBD\x90ng"})
            CHECK(sound(t).empty() && picture(t).empty());
        // Only the file's own extension counts, not a folder's.
        CHECK(picture("bands/a.ogg/x.png") == "bands/a.ogg/x.png" && sound("bands/a.ogg/x.png").empty());
        CHECK(sound("bands/a.png\\x.wav") == "bands/a.png\\x.wav" && picture("bands/a.png\\x.wav").empty());
        // Still refused for where they point, whatever their kind.
        for (std::string const t : {"\\\\host\\share\\a.png", "//host/share/a.ogg", "C:\\x.png", "/x.ogg", "../x.png"})
            CHECK(sound(t).empty() && picture(t).empty());

        // What the mod sets on a band itself is a sound, not a picture: the
        // bells, All Brrr's fw_default.mp3 and the clip for each window, all
        // in the repo's resources (run from the repo root, as run_tests.bat
        // does).
        std::vector<std::string> bundled(std::begin(gucci::bandpath::kBells), std::end(gucci::bandpath::kBells));
        bundled.push_back("fw_default.mp3");
        for (int n = 0; n <= 6; n++)
            bundled.push_back(std::to_string(n) + "f SFX.mp3");
        for (auto const& t : bundled) {
            std::error_code ec;
            CHECK(std::filesystem::is_regular_file(pathOf("resources/" + t), ec) ||
                  std::filesystem::is_regular_file(pathOf("resources/fw_assets/" + t), ec));
            CHECK(sound(t) == t && picture(t).empty());
        }
        // Every file in the repo's resources, by the name Geode installs it
        // under (its name alone, in the resources folder, where a relative
        // name is looked for after the config folder): a sound only when it's
        // one of the mod's own band sounds (which the pickers would take as a
        // sound too), never a picture (the mod sets none it comes with on a
        // band), the rest neither (the songs, the menu's pictures, the FFmpeg
        // DLLs, jmf_showcase.mp4, the click sounds' flacs, the fonts...).
        {
            int files = 0, sounds = 0, pictures = 0, neither = 0, pickerSounds = 0, pickerPictures = 0;
            bool sawVideo = false, sawDll = false;
            std::error_code ec;
            for (std::filesystem::recursive_directory_iterator it("resources", ec), end; !ec && it != end;
                 it.increment(ec)) {
                std::error_code typeEc;
                if (!it->is_regular_file(typeEc))
                    continue;
                auto const u = it->path().filename().u8string();
                std::string const name(u.begin(), u.end());
                files++;
                bool const s = !sound(name).empty(), p = !picture(name).empty();
                CHECK(s == (inModFolders(name) && pickerSound(name) && ownBandName(name, Kind::Sound)));
                CHECK(!p);
                sounds += s;
                pictures += p;
                neither += !s && !p;
                pickerSounds += pickerSound(name);
                pickerPictures += pickerPicture(name);
                if (lowerExt(name) == ".mp4" || lowerExt(name) == ".dll") {
                    CHECK(!s && !p);
                    (lowerExt(name) == ".mp4" ? sawVideo : sawDll) = true;
                }
            }
            CHECK(!ec);
            CHECK(sawVideo && sawDll && sounds == static_cast<int>(bundled.size()) && pictures == 0 && neither > 0);
            CHECK(pickerSounds > sounds && pickerPictures > 0);
            std::printf("fwio: resources: %d files, %d a band's sound (of %d the pickers take as a sound), %d a "
                        "picture (of %d), %d neither (the songs, jmf_showcase.mp4 and the DLLs among them)\n",
                        files, sounds, pickerSounds, pictures, pickerPictures, neither);
        }

        // The review's text, pasted, beside a setup made with the pickers and
        // a pack (one in each slash style and case): read the way planImport
        // reads it (open, bandList, then bandFile for each sound and
        // picture), the setup's files stay and the review's are left out.
        {
            std::string const text =
                R"({"kind":"Calculate settings","format":1,"settings":{"fwac_tiers":[)"
                R"({"audio":"bands/My Pack/ding.ogg","image":"bands/x.png"},)"
                R"({"audio":"fw_default.mp3","image":"bands/Photo.JPG"},)"
                R"({"audio":"fw_5_6.wav","image":""},)"
                R"({"audio":"bands\\My Pack (2)\\a.WAV","image":"bands/My Pack/x.jpeg"},)"
                R"({"audio":"avcodec-62.dll","image":"avcodec-62.dll"},)"
                R"({"audio":"bands/x.png","image":"bands/My Pack/ding.ogg"},)"
                R"({"audio":"jmf_showcase.mp4","image":"jmf_showcase.mp4"},)"
                R"({"audio":"bands/x.png.dll","image":"avfilter-11.dll"}]}})";
            std::vector<std::pair<std::string, std::string>> const want = {
                {"bands/My Pack/ding.ogg", "bands/x.png"},
                {"fw_default.mp3", "bands/Photo.JPG"},
                {"fw_5_6.wav", ""},
                {"bands\\My Pack (2)\\a.WAV", "bands/My Pack/x.jpeg"},
                {"", ""},
                {"", ""},
                {"", ""},
                {"", ""}};
            auto const o = open(text);
            CHECK(o.error == Error::None);
            auto const list = bandList(o.settings["fwac_tiers"].dump(matjson::NO_INDENTATION), kMaxBands);
            CHECK(list && list->size() == want.size());
            bool same = list && list->size() == want.size();
            for (std::size_t i = 0; same && i < want.size(); i++)
                same = sound((*list)[i]["audio"].asString().unwrapOr("?")) == want[i].first &&
                       picture((*list)[i]["image"].asString().unwrapOr("?")) == want[i].second;
            CHECK(same);

            // And the setup's bands through Copy settings and Paste settings
            // again: written as exportText writes them (matjson, indented),
            // read back the same way, each file comes back as it was.
            auto bands = matjson::Value::array();
            for (std::size_t i = 0; i < 4; i++) {
                auto b = matjson::Value::object();
                b["audio"] = want[i].first;
                b["image"] = want[i].second;
                bands.push(b);
            }
            auto s = matjson::Value::object();
            s["fwac_tiers"] = bands;
            auto root = matjson::Value::object();
            root["kind"] = kKind;
            root["format"] = kFormat;
            root["settings"] = s;
            auto const back = open(root.dump(4));
            CHECK(back.error == Error::None);
            auto const again = bandList(back.settings["fwac_tiers"].dump(matjson::NO_INDENTATION), kMaxBands);
            CHECK(again && again->size() == 4);
            bool roundTrip = again && again->size() == 4;
            for (std::size_t i = 0; roundTrip && i < 4; i++)
                roundTrip = sound((*again)[i]["audio"].asString().unwrapOr("?")) == want[i].first &&
                            picture((*again)[i]["image"].asString().unwrapOr("?")) == want[i].second;
            CHECK(roundTrip);
        }

        // Where the mod opens a band's file, the name is checked first: a
        // player's own full path keeps working when it's the right kind, and
        // no other is opened, whatever saved.json says.
        CHECK(ofKind("C:\\Users\\x\\Music\\ding.ogg", Kind::Sound) && !ofKind("C:\\Users\\x\\Music\\ding.ogg", Kind::Picture));
        CHECK(ofKind("/Users/x/Pictures/a.PNG", Kind::Picture) && !ofKind("/Users/x/Pictures/a.PNG", Kind::Sound));
        CHECK(ofKind("3f SFX.mp3", Kind::Sound));
        for (char const* t : {"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Geometry Dash\\geode\\resources\\"
                              "nigelx1.guccibot\\avcodec-62.dll",
                              "/data/user/0/com.geode.launcher/files/geode/resources/nigelx1.guccibot/jmf_showcase.mp4",
                              "C:\\x\\a.png\\", "C:\\x.png\\a", "C:\\x\\.png", "C:\\x\\..", "", "."})
            CHECK(!ofKind(t, Kind::Sound) && !ofKind(t, Kind::Picture));
        // extensionOf, by std::filesystem's rule.
        CHECK(extensionOf("bands/x.PNG") == ".PNG" && extensionOf("x.png.dll") == ".dll" && extensionOf("a.b/c").empty());
        CHECK(extensionOf(".png").empty() && extensionOf("bands/.png").empty() && extensionOf("x.") == ".");
        CHECK(extensionOf("..").empty() && extensionOf(".").empty() && extensionOf("x..png") == ".png");
        CHECK(extensionOf("a.b\\c").empty() && extensionOf("bands\\x.wav") == ".wav" && extensionOf("").empty());

        // openable, asked of a band's file before FMOD or cocos read it: a
        // file of 1 byte to 32 MB, by its size alone (files made at those
        // sizes in the system's temp folder, then removed).
        CHECK(kMaxFileBytes == std::uintmax_t{32} * 1024 * 1024);
        {
            std::error_code ec;
            auto const dir = std::filesystem::temp_directory_path(ec) /
                             ("gb_fwio_bandfiles_" + std::to_string(std::random_device{}()));
            std::filesystem::create_directories(dir, ec);
            CHECK(!ec && std::filesystem::is_directory(dir, ec));
            auto const make = [&](char const* name, std::uintmax_t size) {
                auto const p = dir / name;
                { std::ofstream out(p, std::ios::binary); }
                std::error_code sizeEc;
                std::filesystem::resize_file(p, size, sizeEc);
                CHECK(!sizeEc && std::filesystem::file_size(p, sizeEc) == size);
                return p;
            };
            CHECK(!openable(dir / "missing.png"));
            CHECK(!openable(dir));
            std::filesystem::create_directories(dir / "folder.png", ec);
            CHECK(!openable(dir / "folder.png"));
            CHECK(!openable(make("empty.png", 0)));
            CHECK(openable(make("one.ogg", 1)));
            CHECK(openable(make("full.png", kMaxFileBytes)));
            CHECK(!openable(make("over.png", kMaxFileBytes + 1)));
            std::filesystem::remove_all(dir, ec);
            CHECK(!ec && !std::filesystem::exists(dir, ec));
        }

#if defined(_WIN32)
        // On Windows (std::filesystem splits at either slash there, as the
        // rule does): extensionOf against std::filesystem's own extension,
        // and ofKind and bandFile against the pickers' rule, for every random
        // name inModFolders keeps, made of short random parts and an ending
        // from a list of right, wrong and nearly right extensions: as it is
        // (no name in bands/, so an import keeps none of them) and in bands/
        // (where an import keeps what the pickers would take).
        {
            std::mt19937 rng(20261129);
            char const alphabet[] = {'a', 'x', 'B', '.', '.', ' ', '/', '\\', '-', '_', '1'};
            std::vector<std::string> const endings = {
                ".png", ".PNG", ".Png", ".jpg", ".JPG", ".jpeg", ".JpEg", ".ogg", ".OGG", ".mp3", ".MP3", ".wav",
                ".Wav", ".dll", ".mp4", ".flac", ".webp", ".gif", "", ".", "..", ".png.dll", ".dll.png",
                ".ogg.png", ".png.ogg", ".pngx", ".png ", " .png", ".png.", "png", ".jpe", ".mp33", ".og",
                ".png/x", ".ogg\\x", "/.png", "\\x.wav", "/a.ogg", "\\b.JPG"};
            std::uniform_int_distribution<int> len(0, 6), pick(0, static_cast<int>(sizeof alphabet) - 1),
                ending(0, static_cast<int>(endings.size()) - 1);
            int judged = 0, asSound = 0, asPicture = 0, extDiffer = 0, kindDiffer = 0, inBandsJudged = 0, inBandsKept = 0;
            for (int n = 0; n < 200000; n++) {
                std::string s(static_cast<std::size_t>(len(rng)), ' ');
                for (auto& c : s)
                    c = alphabet[pick(rng)];
                s += endings[static_cast<std::size_t>(ending(rng))];
                if (!inModFolders(s))
                    continue;
                judged++;
                auto const u = pathOf(s).extension().u8string();
                extDiffer += std::string(u.begin(), u.end()) != extensionOf(s);
                bool const ps = pickerSound(s), pp = pickerPicture(s);
                kindDiffer += ps != ofKind(s, Kind::Sound) || pp != ofKind(s, Kind::Picture);
                kindDiffer += (sound(s) == s) != (ps && ownBandName(s, Kind::Sound)) ||
                              (picture(s) == s) != (pp && ownBandName(s, Kind::Picture));
                asSound += ps;
                asPicture += pp;
                std::string const b = "bands/" + s;
                if (inModFolders(b)) {
                    inBandsJudged++;
                    bool const bs = pickerSound(b), bp = pickerPicture(b);
                    kindDiffer += (sound(b) == b) != bs || (picture(b) == b) != bp;
                    kindDiffer += !sound(b).empty() && sound(b) != b;
                    kindDiffer += !picture(b).empty() && picture(b) != b;
                    inBandsKept += bs || bp;
                }
            }
            CHECK(extDiffer == 0 && kindDiffer == 0 && asSound > 1000 && asPicture > 1000 && inBandsKept > 1000);
            std::printf("fwio: 200000 random names: %d kept by inModFolders, %d a sound, %d a picture; %d extensions "
                        "unlike std::filesystem's; the same %d in bands/, %d kept; %d judged unlike the pickers and "
                        "the naming rule\n",
                        judged, asSound, asPicture, extDiffer, inBandsJudged, inBandsKept, kindDiffer);
        }
#endif
    }

    // A settings text names a file the mod comes with only when it's one of
    // the sounds the mod sets on a band itself, byte for byte (bandSound: the
    // bells, fw_default.mp3, the clip for each window), and anything else
    // only in bands/ (modsOwnName); and where a band's file is opened, every
    // spelling of one file is one file (onDisk). Found by an independent
    // review: a text could name the mod's songs (big_brrr*.mp3,
    // jupiter_music.mp3), which FMOD decodes whole at a band's first marker,
    // 24 to 53 MB each, and on Windows and macOS each in another case
    // (BIG_BRRR.MP3), which opened the same file under a name the caches
    // hadn't seen: up to 256 bands, one decode each.
    {
        cases++;
        using gucci::bandpath::bandSound;
        using gucci::bandpath::inBands;
        using gucci::bandpath::inModFolders;
        using gucci::bandpath::kBells;
        using gucci::bandpath::Kind;
        using gucci::bandpath::modsOwnName;
        using gucci::bandpath::ofKind;
        using gucci::bandpath::onDisk;
        auto const sound = [](std::string const& t) { return bandFile(t, Kind::Sound); };
        auto const picture = [](std::string const& t) { return bandFile(t, Kind::Picture); };
        auto const pathOf = [](std::string const& s) {
            return std::filesystem::path(std::u8string(s.begin(), s.end()));
        };
        // A name with its ASCII letters' case flipped by the bits of `bits`
        // (letter i by bit i % 5), so 0 is the name as it is.
        auto const recase = [](std::string s, unsigned bits) {
            int letter = 0;
            for (auto& c : s) {
                unsigned char const u = static_cast<unsigned char>(c);
                if (!std::isalpha(u))
                    continue;
                if ((bits >> (letter++ % 5)) & 1u)
                    c = static_cast<char>(std::isupper(u) ? std::tolower(u) : std::toupper(u));
            }
            return s;
        };

        // The mod's own band sounds: each in the repo's resources, under
        // 0.5 MB, kept as a sound and never as a picture.
        std::vector<std::string> own(std::begin(kBells), std::end(kBells));
        own.push_back("fw_default.mp3");
        for (int n = 0; n <= 6; n++)
            own.push_back(std::to_string(n) + "f SFX.mp3");
        CHECK(own.size() == 15);
        for (auto const& t : own) {
            std::error_code ec;
            auto f = pathOf("resources/" + t);
            if (!std::filesystem::is_regular_file(f, ec))
                f = pathOf("resources/fw_assets/" + t);
            CHECK(std::filesystem::is_regular_file(f, ec));
            std::error_code sizeEc;
            auto const size = std::filesystem::file_size(f, sizeEc);
            CHECK(!sizeEc && size > 0 && size < 512 * 1024);
            CHECK(bandSound(t) && ownBandName(t, Kind::Sound) && modsOwnName(t, Kind::Sound) &&
                  !modsOwnName(t, Kind::Picture));
            CHECK(sound(t) == t && picture(t).empty());
        }

        // Every other sound and picture in the repo's resources, by the name
        // Geode installs it under, is left out of an import, as it is and in
        // other cases: the songs (each over 2 MB), the Credits page's clip,
        // the menu's pictures. The mod's own band sounds in another case are
        // left out too.
        {
            int leftOut = 0, songs = 0, spellings = 0;
            std::error_code ec;
            for (std::filesystem::recursive_directory_iterator it("resources", ec), end; !ec && it != end;
                 it.increment(ec)) {
                std::error_code typeEc;
                if (!it->is_regular_file(typeEc))
                    continue;
                auto const u = it->path().filename().u8string();
                std::string const name(u.begin(), u.end());
                bool const isOwn = std::find(own.begin(), own.end(), name) != own.end();
                CHECK(bandSound(name) == isOwn);
                CHECK(gucci::bandpath::packsBundled(name) == (isOwn ? name : std::string()));
                if (!isOwn && (ofKind(name, Kind::Sound) || ofKind(name, Kind::Picture))) {
                    leftOut++;
                    CHECK(inModFolders(name));
                    CHECK(sound(name).empty() && picture(name).empty());
                    std::error_code sizeEc;
                    songs += ofKind(name, Kind::Sound) && std::filesystem::file_size(it->path(), sizeEc) > (2u << 20);
                }
                for (unsigned bits = 1; bits < 32; bits++) {
                    std::string const v = recase(name, bits);
                    if (v == name)
                        continue;
                    spellings++;
                    CHECK(!bandSound(v));
                    CHECK(sound(v).empty() && picture(v).empty());
                }
            }
            CHECK(!ec && leftOut >= 29 && songs >= 13 && spellings > 1000);
            std::printf("fwio: resources: %d sounds and pictures that aren't a band's sound left out (%d songs over "
                        "2 MB among them), and %d other spellings of every file\n",
                        leftOut, songs, spellings);
        }

        // The mod's own band sounds only byte for byte: in another case, with
        // a space, a dot or a digit more or less, a lookalike letter, a
        // folder before them: left out.
        for (std::string const t :
             {"FW_DEFAULT.MP3", "Fw_default.mp3", "fw_default.MP3", "FW_1.WAV", "fw_1.WAV", "Fw_9_12.wav",
              "3F SFX.mp3", "3f sfx.mp3", "3f SFX.MP3", "3f  SFX.mp3", "3fSFX.mp3", "3f SFX .mp3", "7f SFX.mp3",
              "10f SFX.mp3", "03f SFX.mp3", "f SFX.mp3", "-1f SFX.mp3", "fw_10.wav", "fw_0.wav", "fw_5.wav",
              "fw_default.mp3.mp3", "fw_default (2).mp3", "fw_default_.mp3", "resources/fw_default.mp3",
              "fw_assets/fw_1.wav", "x/fw_1.wav", "fw_1.wav.wav", "\xEF\xBD\x86w_1.wav", "fw\xE2\x80\x8B_1.wav",
              "big_brrr.mp3", "big_brrr_brrrbot.mp3", "jupiter_music.mp3", "juice_song.ogg"}) {
            CHECK(!bandSound(t) && !modsOwnName(t, Kind::Sound));
            CHECK(gucci::bandpath::packsBundled(t).empty());  // a sound pack's: the default clip
            CHECK(sound(t).empty() && picture(t).empty());
        }

        // In bands/: kept in any case of what comes after bands/ (where it's
        // opened, onDisk makes those one file), and only with bands spelled
        // as the mod writes it, first.
        for (std::string const t : {"bands/x.ogg", "bands/X.OGG", "bands\\My Pack\\Ding.Ogg", "bands/BIG_BRRR.MP3",
                                    "bands/fw_default.mp3", "bands/a/b/c.ogg"})
            CHECK(inBands(t) && modsOwnName(t, Kind::Sound) && sound(t) == t && picture(t).empty());
        for (std::string const t : {"bands/x.png", "bands/X.JPG", "bands\\My Pack\\jupiter_sky.png"})
            CHECK(inBands(t) && modsOwnName(t, Kind::Picture) && picture(t) == t && sound(t).empty());
        for (std::string const t : {"BANDS/x.ogg", "Bands/x.ogg", "bandS/x.png", "bandsx.ogg", "bands2/x.ogg",
                                    "my bands/x.ogg", "xbands/x.png", "bands.ogg", "bands", "bands/", "bands\\",
                                    " bands/x.ogg", "bands /x.ogg", "./bands/x.ogg", "x.png", "a.b.c.ogg",
                                    "jupiter_sky.png", "JUPITER_SKY.PNG", "gbot_logo_336.png", "fw_assets/x.png"}) {
            CHECK(!(inBands(t) && inModFolders(t)));
            CHECK(sound(t).empty() && picture(t).empty());
        }

        // The review's text, pasted: 256 bands (the most a text brings), each
        // sound one of the 13 songs, spelled another way for each band (the
        // first time as it is), each picture one of the mod's pictures
        // likewise, the mod's own band sounds in another case among them.
        // Every band comes in; none keeps its sound or picture.
        {
            std::vector<std::string> const songs = {
                "big_brrr.mp3",          "big_brrr_maybach.mp3",  "big_brrr_romo.mp3",       "big_brrr_grizzley.mp3",
                "big_brrr_redkingdom.mp3", "big_brrr_lemonade.mp3", "big_brrr_brrrbot.mp3",  "big_brrr_youngsta.mp3",
                "big_brrr_knockerz.mp3", "big_brrr_toosii.mp3",   "big_brrr_sexyy.mp3",      "big_brrr_saweetie.mp3",
                "jupiter_music.mp3"};
            std::vector<std::string> const pictures = {"jupiter_sky.png", "solar_sky.png", "jupiter_city.png",
                                                       "gbot_logo_336.png"};
            for (auto const& t : songs) {
                std::error_code ec;
                CHECK(std::filesystem::file_size(pathOf("resources/" + t), ec) > (2u << 20) && !ec);
            }
            auto list = matjson::Value::array();
            std::set<std::string> spelled;
            for (std::size_t i = 0; i < kMaxBands; i++) {
                std::string audio = recase(songs[i % songs.size()], static_cast<unsigned>(i / songs.size()));
                if (i % 32 == 31)
                    audio = recase(own[(i / 32) % own.size()], 1 + static_cast<unsigned>(i / 32));
                std::string const image =
                    recase(pictures[i % pictures.size()], static_cast<unsigned>(i / pictures.size()) % 32);
                spelled.insert(audio);
                auto b = matjson::Value::object();
                b["min"] = 0;
                b["max"] = 999;
                b["audio"] = audio;
                b["image"] = image;
                list.push(b);
            }
            CHECK(spelled.size() == kMaxBands);
            auto s = matjson::Value::object();
            s["fw_default_look"] = false;
            s["fwac_play_sounds"] = true;
            s["fwac_tiers"] = list;
            auto root = matjson::Value::object();
            root["kind"] = kKind;
            root["format"] = kFormat;
            root["settings"] = s;
            auto const o = open(root.dump(matjson::NO_INDENTATION));
            CHECK(o.error == Error::None);
            auto const bands = bandList(o.settings["fwac_tiers"].dump(matjson::NO_INDENTATION), kMaxBands);
            CHECK(bands && bands->size() == kMaxBands);
            int kept = 0;
            for (std::size_t i = 0; bands && i < bands->size(); i++) {
                kept += !sound((*bands)[i]["audio"].asString().unwrapOr("?")).empty();
                kept += !picture((*bands)[i]["image"].asString().unwrapOr("?")).empty();
            }
            CHECK(kept == 0);
            std::printf("fwio: the review's text: %zu bands, %zu spellings of the songs and band sounds, %d sounds or "
                        "pictures kept\n",
                        bands ? bands->size() : std::size_t{0}, spelled.size(), kept);
        }

#if defined(_WIN32)
        // onDisk, where a band's file is opened (Windows, whose file system
        // looks a name up in either case): a file made in the system's temp
        // folder, asked for in other cases and with the other slash, gives
        // one path, spelled as it was made; so does its 8.3 short name on a
        // volume that makes them; a missing file comes back as it was given.
        {
            std::error_code ec;
            auto const dir = std::filesystem::temp_directory_path(ec) /
                             ("gb_fwio_ondisk_" + std::to_string(std::random_device{}()));
            std::filesystem::create_directories(dir / L"Sub Folder", ec);
            CHECK(!ec);
            auto const made = dir / L"Sub Folder" / L"Ding Long Name.ogg";
            {
                std::ofstream out(made, std::ios::binary);
                out << "x";
            }
            auto const want = onDisk(made);
            CHECK(want.filename().native() == L"Ding Long Name.ogg" && want.parent_path().filename().native() == L"Sub Folder");
            CHECK(std::filesystem::equivalent(want, made, ec) && !ec);
            CHECK(!(want.native().size() >= 2 && (want.native()[0] == L'\\' || want.native()[0] == L'/') &&
                    (want.native()[1] == L'\\' || want.native()[1] == L'/')));
            int spellings = 0;
            for (auto const& v : {dir / L"SUB FOLDER" / L"DING LONG NAME.OGG", dir / L"sub folder" / L"ding long name.ogg",
                                  dir / L"Sub Folder" / L"Ding Long Name.OGG", dir / L"sUB fOLDER" / L"dING lONG nAME.oGG",
                                  std::filesystem::path(dir.native() + L"/sub folder/DING long name.ogg")}) {
                spellings++;
                CHECK(onDisk(v).native() == want.native());
            }
            bool shortChecked = false;
            wchar_t shortBuf[2048] = {};
            unsigned long const n = GetShortPathNameW(made.c_str(), shortBuf, 2048);
            if (n > 0 && n < 2048) {
                std::filesystem::path const shortName(shortBuf);
                if (shortName.filename().native() != made.filename().native()) {
                    shortChecked = true;
                    CHECK(onDisk(shortName).native() == want.native());
                }
            }
            auto const missing = dir / L"Sub Folder" / L"nope.ogg";
            CHECK(onDisk(missing).native() == missing.native());
            std::filesystem::remove_all(dir, ec);
            CHECK(!ec && !std::filesystem::exists(dir, ec));
            std::printf("fwio: onDisk: %d other spellings of one file gave its own name%s\n", spellings,
                        shortChecked ? ", and so did its 8.3 short name"
                                     : " (no 8.3 short name on this volume, so that wasn't checked)");
        }
#endif
    }

    presets();
    cases++;
    speedAndBands();
    cases++;
    releases();
    cases++;

    if (fails) {
        std::printf("fwio: %d of the checks in %d cases FAILED\n", fails, cases);
        return 1;
    }
    std::printf("fwio: all %d cases pass\n", cases);
    return 0;
}
