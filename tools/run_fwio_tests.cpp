// Calculate's settings import and export (src/analysis/ac/fw_import_rules.hpp),
// outside the game. Run by run_tests.bat. What Paste settings and Import from
// file accept and refuse (empty, not JSON, other JSON, too long), how one
// setting is read (a missing key keeps its value, the wrong kind of value is
// refused, a number outside the limits is clamped, a whole-number setting
// refuses 5.5), floats written short that read back as the same float, a
// band's text, sound and picture emptied when they aren't UTF-8 (tools/utf8.hpp),
// and a settings text's band sound or picture kept only when it names a file
// in the mod's own folders, never a network path, with a bell an older build
// saved as a full path into fw_assets named by its own name (tools/band_path.hpp).
#include "analysis/ac/fw_import_rules.hpp"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <filesystem>
#include <iterator>
#include <cstdio>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <vector>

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
            "fwac_fast_subtick", "fwac_subframe_all", "fwac_joint_setup_sweep", "fwac_entry_sweep",
            "fwac_show_setup_range", "fwac_mark_setup_varying", "fwac_setup_hold_modes", "fwac_show_hz",
            "fwac_analysis_visuals", "fwac_lock_camera", "fwac_hide_spawn", "fwac_leg_trail", "fwac_adaptive_budget",
            "fwac_full_range_sweep", "fwac_check_past_next", "fwac_two_player_fixes2", "fwac_ship_steering",
            "fwac_subtick_off_tick_edges", "fwac_steer_subtick_merge", "fwac_test_ship_releases",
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
                                    std::string("\xF0\x9F\x8E\xAF 1f"), std::string("\xF4\x8F\xBF\xBF"),
                                    std::string("a\0b", 3)}) {
            CHECK(valid(t));
            CHECK(bandText(t) == t);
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
        using gucci::bandpath::networkOrDevice;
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
            CHECK(bandFile(t).empty());
        }
        // Kept: what the mod writes and offers (Choose a sound and Import
        // folder: bands/x; a sound pack: bands/<pack>/x; All Brrr's and the
        // bells' bundled names; the clips for each window), names in other
        // languages, either slash between folders, and names that only look
        // like a device's.
        std::vector<std::string> const kept = {
            "fw_default.mp3", "fw_1.wav", "fw_5_6.wav", "fw_9_12.wav", "3f SFX.mp3", "bands/ding.ogg", "bands/x.png",
            "bands/My Pack/ding (2).ogg", "bands/My Pack (2)/a.wav", "bands\\My Pack\\ding.ogg", "bands/Vid\xC3\xA9o.ogg",
            "bands/\xE5\xAE\x8C\xE7\x92\xA7.png", "bands/\xF0\x9F\x8E\xAF.png", "fw_assets/star.png", "a.b.c.ogg",
            "x.png", "CONSOLE.ogg", "console", "COM10.ogg", "comet.png", "nullish.png", "LPT.png", "auxiliary.wav",
            "CON_1.ogg", "bands/a b/c d.ogg", std::string(1020, 'a') + ".ogg"};
        for (auto const& t : kept) {
            CHECK(inModFolders(t));
            CHECK(bandFile(t) == t);
        }
        // No sound or picture stays none: the band's own default.
        CHECK(bandFile("").empty());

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
            CHECK(bandFile(audio).empty() && bandFile(image).empty());
        }
        auto const own = open(R"({"kind":"Calculate settings","settings":{"fwac_tiers":[)"
                              R"({"audio":"bands/My Pack/ding.ogg","image":"bands/x.png"},{"audio":"fw_default.mp3"}]}})");
        CHECK(own.error == Error::None);
        CHECK(bandFile(own.settings["fwac_tiers"][0]["audio"].asString().unwrapOr("?")) == "bands/My Pack/ding.ogg");
        CHECK(bandFile(own.settings["fwac_tiers"][0]["image"].asString().unwrapOr("?")) == "bands/x.png");
        CHECK(bandFile(own.settings["fwac_tiers"][1]["audio"].asString().unwrapOr("?")) == "fw_default.mp3");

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
                    ruled = ruled && (bandFile(got) == t) == (group == &kept);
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
            CHECK(sharedName(bell) == bell && bandFile(std::string(bell)) == bell);
            for (auto const& folder : folders) {
                std::string const saved = folder + std::string(bell);
                CHECK(sharedName(saved) == bell);
                CHECK(bandFile(saved) == bell);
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
            CHECK(bandFile(t).empty());
        }
        // And names that aren't full paths, so not a save folder's: as they
        // are, which an import keeps or leaves out by inModFolders alone (a
        // relative fw_assets is looked for in the config folder, then the
        // resources, as it always was).
        for (std::string const t : {"", "fw_default.mp3", "bands/fw_1.wav", "fw_assets/fw_1.wav", "fw_assets\\fw_9_12.wav",
                                    "bands/My Pack/fw_assets/fw_1.wav", "C:fw_assets\\fw_1.wav"}) {
            CHECK(sharedName(t) == t);
            CHECK(bandFile(t) == (inModFolders(t) ? t : std::string()));
        }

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
                auto const audio = bandFile((*list)[i]["audio"].asString().unwrapOr("?"));
                auto const image = bandFile((*list)[i]["image"].asString().unwrapOr("?"));
                same = audio == std::string(kBells[i]) &&
                       audio == sharedName((*saved)[i]["audio"].asString().unwrapOr("")) && image.empty() &&
                       image == sharedName((*saved)[i]["image"].asString().unwrapOr(""));
            }
            CHECK(same);
        }
    }

    if (fails) {
        std::printf("fwio: %d of the checks in %d cases FAILED\n", fails, cases);
        return 1;
    }
    std::printf("fwio: all %d cases pass\n", cases);
    return 0;
}
