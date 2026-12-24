// The check in front of matjson::parse (src/tools/json_guard.hpp and
// json_parse.hpp), outside the game. Run by run_tests.bat. A text nested
// thousands deep is refused before matjson's parser (which calls itself once
// per [ or {) runs out of stack; a decimal std::stod throws on (1e999, 1e-999)
// is refused where matjson reads decimals with stod (Android, macOS, iOS),
// and left to matjson on Windows (from_chars: an error, no crash); whole
// numbers are never refused (from_chars everywhere); the check never reads
// past the text's end; texts in every format the mod reads (a settings
// export, a band pack, a theme, presets, a .fwac, an Assistant Access
// request) pass and parse exactly as matjson parses them; a text of more
// than about a million values (a band pack's 32 MB of zeros) is refused,
// while a long macro's .fwac passes the limit fromJson uses (sized(), one
// value for every 8 bytes); and 16 MB is quick.
// Both decimal rules are tested here on Windows, the stod one with this
// computer's strtod.
#include "analysis/ac/fw_import_rules.hpp"  // shortFloat, as exportText writes floats
#include "tools/json_parse.hpp"

#include <cfloat>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

using namespace gucci::jsonguard;

static int fails = 0;
#define CHECK(c)                                             \
    do {                                                     \
        if (!(c)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #c); \
            fails++;                                         \
        }                                                    \
    } while (0)

static Options stodRule() {
    Options o;
    o.stodDecimals = true;
    return o;
}
static Options fromCharsRule() {
    Options o;
    o.stodDecimals = false;
    return o;
}
static bool passes(std::string_view t, Options const& o) {
    return check(t, o).empty();
}
static bool passesBoth(std::string_view t) {
    return passes(t, stodRule()) && passes(t, fromCharsRule());
}
// The check passes it and it parses exactly as matjson::parse parses it.
static bool sameAsMatjson(std::string_view t) {
    if (!passesBoth(t))
        return false;
    auto a = parse(t);
    auto b = matjson::parse(t);
    return a.isOk() && b.isOk() && a.unwrap() == b.unwrap();
}

// A settings text as exportText writes it (fw_settings_store.cpp): every key
// in its tables, the bands as a list, floats written short, at their limits.
static std::string settingsText(int indent, bool atMax) {
    auto s = matjson::Value::object();
    for (char const* k :
         {"fwac_enabled", "fwac_subframe_probe", "fwac_cbf_whole_markers", "fwac_cbf_tick_ground",
          "fwac_lstar_use_nerve", "fwac_lstar_use_fatigue", "fwac_lstar_use_cps", "fwac_subframe_bisect",
          "fwac_fast_subtick", "fwac_subframe_all", "fwac_joint_setup_sweep", "fwac_setup_across_releases", "fwac_entry_sweep",
          "fwac_show_setup_range", "fwac_mark_setup_varying", "fwac_setup_hold_modes", "fwac_show_hz",
          "fwac_analysis_visuals", "fwac_lock_camera", "fwac_hide_spawn", "fwac_leg_trail", "fwac_adaptive_budget",
          "fwac_full_range_sweep", "fwac_check_past_next", "fwac_two_player_fixes2", "fwac_ship_steering",
          "fwac_subtick_off_tick_edges", "fwac_steer_subtick_merge", "fwac_test_dash_releases", "fwac_test_ship_releases",
          "fwac_test_all_releases", "fwac_orb_aware_skip", "fwac_analysis_overlay", "fwac_show_markers",
          "fwac_show_desynced", "fwac_show_timing", "fwac_show_hud", "fwac_play_sounds", "fwac_circle_skin",
          "fwac_lstar_enabled", "fwac_lstar_hud", "fwac_dependent_search", "fwac_suggest", "fwac_label_releases",
          "fw_default_look", "fw_default_look_bells"})
        s[k] = atMax;
    struct I {
        char const* k;
        int64_t lo, hi;
    };
    for (I i : {I{"fwac_algorithm", 0, 1}, I{"fwac_sweep_range", 1, 32}, I{"fwac_max_window", 0, 65},
                I{"fwac_max_frames", 12, 2400}, I{"fwac_slack", 0, 20}, I{"fwac_recovery_range", 0, 20},
                I{"fwac_steer_reaction", 50, 500}, I{"fwac_cbf_readout_threshold", 0, 20},
                I{"fwac_subframe_scan_percent", 1, 100}, I{"fwac_tight_threshold", 0, 20},
                I{"fwac_subframe_decimals", 0, 4}, I{"fwac_label_window", 0, 999},
                I{"fwac_label_test_count", 1, 100}, I{"fwac_suggest_below", 1, 10}, I{"fwac_suggest_z", 1, 8},
                I{"fwac_time_cap", 0, 600}, I{"fwac_cbf_input_hz", 240, 32000000000}})
        s[i.k] = atMax ? i.hi : i.lo;
    struct D {
        char const* k;
        double lo, hi;
    };
    for (D d : {D{"fwac_lstar_respawn", 0.0, 60.0}, D{"fwac_lstar_target", 1.0, 1e9}, D{"fwac_lstar_nerve", 0.0, 1.0},
                D{"fwac_lstar_fatigue", 0.0, 1.0}, D{"fwac_lstar_cps", 0.0, 4.0}})
        s[d.k] = atMax ? d.hi : d.lo;
    struct F {
        char const* k;
        float lo, hi;
    };
    for (F f : {F{"fwac_sound_volume", 0.f, 1.f}, F{"fwac_marker_radius", 4.f, 60.f}, F{"fwac_marker_scale", 0.1f, 2.f},
                F{"fwac_circle_dot", 1.f, 30.f}, F{"fwac_circle_per_frame", 0.f, 10.f},
                F{"fwac_circle_max", 1.f, 120.f}, F{"fwac_hud_scale", 0.1f, 2.f}, F{"fwac_lstar_hud_scale", 0.1f, 2.f},
                F{"fwac_label_cbf", 0.f, 999.f}, F{"fwac_ring_width", 0.5f, 5.f}})
        s[f.k] = matjson::Value(gucci::fwio::shortFloat(atMax ? f.hi : f.lo));
    auto bands = matjson::Value::array();
    for (int b = 0; b < 8; b++) {
        auto o = matjson::Value::object();
        o["id"] = b + 1;
        o["min"] = matjson::Value(gucci::fwio::shortFloat(b * 1.25f));
        o["max"] = matjson::Value(gucci::fwio::shortFloat(b * 1.25f + 0.3f));
        o["text"] = "Band \"" + std::to_string(b) + "\" [x] {y}";
        o["audio"] = "C:\\Users\\someone\\clicks\\band.ogg";
        o["hud"] = true;
        o["shape"] = 2;
        o["r"] = matjson::Value(gucci::fwio::shortFloat(0.996f));
        o["a"] = 1;
        o["pulsescale"] = matjson::Value(gucci::fwio::shortFloat(1.4f));
        bands.push(o);
    }
    s["fwac_tiers"] = bands;
    auto root = matjson::Value::object();
    root["kind"] = "Calculate settings";
    root["format"] = 1;
    root["version"] = "v2.0.2";
    root["settings"] = s;
    return root.dump(indent);
}

int main() {
    int cases = 0;

    // Nesting: refused past 64, before matjson's parser (which calls itself
    // once a level) can run out of stack. These texts crash the game today.
    {
        cases++;
        std::string const brackets(100 * 1024, '[');
        CHECK(!passes(brackets, stodRule()) && !passes(brackets, fromCharsRule()));
        CHECK(check(brackets) == "it's nested too deep");
        CHECK(!parse(brackets));
        std::string objects;
        while (objects.size() < (std::size_t{1} << 20))
            objects += "{\"a\":";
        CHECK(!passes(objects, fromCharsRule()) && !parse(objects));
        // Closed again, the same.
        std::string closed = std::string(5000, '[') + std::string(5000, ']');
        CHECK(!parse(closed));
        // 64 deep is in, 65 isn't.
        std::string const d64 = std::string(64, '[') + std::string(64, ']');
        std::string const d65 = std::string(65, '[') + std::string(65, ']');
        CHECK(passesBoth(d64) && sameAsMatjson(d64));
        CHECK(!passes(d65, fromCharsRule()) && !parse(d65));
        std::string mixed;
        for (int i = 0; i < 40; i++)
            mixed += "{\"k\":[";
        CHECK(!parse(mixed + "1"));
        // Brackets in a string aren't nesting, and an escaped quote doesn't
        // end the string.
        std::string const inString = "[\"" + std::string(100000, '[') + "\"]";
        CHECK(sameAsMatjson(inString));
        std::string const escaped = "[\"\\\"" + std::string(1000, '{') + "\\\\\"]";
        CHECK(sameAsMatjson(escaped));
        // Closers in a string don't let a deep text through.
        std::string const sneaky = std::string(60, '[') + "\"]]]]]]]]]]]]\"," + std::string(10, '[');
        CHECK(!passes(sneaky, fromCharsRule()));
        // Depth comes back down between siblings: many shallow ones are fine.
        std::string siblings = "[";
        for (int i = 0; i < 5000; i++)
            siblings += std::string(i ? "," : "") + "[[[[1]]]]";
        siblings += "]";
        CHECK(sameAsMatjson(siblings));
    }

    // Decimals: where stod reads them, one it throws on is refused; on
    // Windows (from_chars) matjson reports it itself and isn't crashed.
    {
        cases++;
        for (char const* t : {"1e999", "-1e999", "1e-999", "-1e-999", "2e308", "1.5e+999", "[1e999]", "{\"x\":-1e999}",
                              "[0, 1, 2, 1e-999]", "{\"kind\":\"Calculate settings\",\"settings\":{\"fwac_slack\":1e999}}"}) {
            CHECK(!passes(t, stodRule()));
            CHECK(check(t, stodRule()) == "a number in it is out of range");
            CHECK(passes(t, fromCharsRule()));
            (void)parse(t);  // refused here, or matjson's to read with from_chars: never a crash
        }
        // Past a double's top, from_chars (Windows) reports it and matjson says it isn't JSON.
        CHECK(!parse("1e999") && !parse("[-1e999]"));
        std::printf("jsonguard: here, 1e-999 parses %s\n", parse("1e-999") ? "(as 0)" : "as an error");
#if defined(_WIN32)
        CHECK(!kStodDecimals);
#else
        CHECK(kStodDecimals);
#endif
        // In range: never refused.
        for (char const* t : {"0", "-0", "0.0", "1.5", "-0.5e-3", "1E5", "1e+5", "1e308", "1.7976931348623157e308",
                              "2.2250738585072014e-308", "1e-300", "0.07999999821186066", "1000000000.0",
                              "123456789012345678901234567890.5", "[1.5,-2.25,3e10]"}) {
            CHECK(passesBoth(t));
            CHECK(sameAsMatjson(t));
        }
        char buf[512];
        std::snprintf(buf, sizeof buf, "%f", DBL_MAX);  // the longest "%f" double: 316 characters
        CHECK(passes(buf, stodRule()) && sameAsMatjson(buf));
        std::snprintf(buf, sizeof buf, "%.17g", DBL_MIN);
        CHECK(passes(buf, stodRule()));
        // Too long to read quickly, where stod reads decimals.
        std::string const longDecimal = "0." + std::string(500, '7');
        CHECK(check(longDecimal, stodRule()) == "a number in it is too long");
        CHECK(passes(longDecimal, fromCharsRule()));
        std::string const fine = "0." + std::string(300, '7');
        CHECK(passes(fine, stodRule()));
        std::string const megaDecimal = "[0." + std::string(1 << 20, '3') + "]";
        CHECK(!passes(megaDecimal, stodRule()));
        // Whole numbers go through from_chars everywhere: never refused, and
        // one past 64 bits is matjson's error, no crash.
        std::string const digits(400, '9');
        CHECK(passesBoth(digits) && passesBoth("-" + digits) && passesBoth("[" + digits + "]"));
        CHECK(!parse(digits) && !parse("-" + digits));
        std::string const hugeWhole(1 << 20, '1');
        CHECK(passesBoth(hugeWhole) && !parse(hugeWhole));
        CHECK(sameAsMatjson("[18446744073709551615, -9223372036854775808, 0, -1]"));
    }

    // The end of the text: a number in its last bytes is read only as far as
    // the text goes, never past it; cut-off texts are left to matjson.
    {
        cases++;
        std::string const memory = "[1e30" "9999]";
        CHECK(passes(std::string_view(memory.data(), 5), stodRule()));  // 1e30, not 1e309999
        std::string const memory2 = "1e9" "99";
        CHECK(passes(std::string_view(memory2.data(), 3), stodRule()));
        CHECK(!passes(std::string_view(memory2.data(), 5), stodRule()));
        CHECK(passesBoth("5") && sameAsMatjson("5"));
        for (char const* t : {"-", "1.", "1e", "1e+", "-.5", "{\"a\":[1,2", "[\"abc", "[1.5", "[-", "\"\\u12", "[\"\\",
                              "{\"kind\":\"Calculate settings\",\"settings\":{\"fwac_slack\":2,", "{\"a\"", "tru", "["}) {
            CHECK(passesBoth(t));
            CHECK(!parse(t));
        }
        CHECK(passesBoth("") && !parse(""));
        // NUL bytes, in a string and out of one.
        std::string const nulOut("[1,\0,2]", 7), nulIn("[\"a\0b\"]", 7);
        CHECK(passesBoth(nulOut) && !parse(nulOut));
        CHECK(passesBoth(nulIn) && !parse(nulIn));
        // Escapes and surrogates matjson takes, and ones it refuses.
        CHECK(sameAsMatjson("[\"\\ud83d\\ude00 \\u00e9 \\n\\t\\\\ \\/ \\\"\"]"));
        CHECK(sameAsMatjson("[\"\\udc00\"]"));  // a lone low surrogate: matjson takes it
        CHECK(passesBoth("[\"\\ud83d\"]") && !parse("[\"\\ud83d\"]"));
        CHECK(passesBoth("[\"\\x\"]") && !parse("[\"\\x\"]"));
    }

    // Every format the mod reads through the check passes, and parses
    // exactly as before.
    {
        cases++;
        for (int indent : {matjson::NO_INDENTATION, 4})
            for (bool atMax : {false, true}) {
                auto const t = settingsText(indent, atMax);
                CHECK(sameAsMatjson(t));
                CHECK(sameAsMatjson("\r\n  " + t + "\r\n"));
            }
        // The bands as the string saved.json holds (planImport reads that too).
        auto const bandsString = matjson::parse(settingsText(0, true)).unwrap()["settings"]["fwac_tiers"].dump(0);
        CHECK(sameAsMatjson(bandsString));
        // A band pack's bandsounds.json (band_files.cpp).
        CHECK(sameAsMatjson(R"({
    "format": "band sounds",
    "version": 1,
    "name": "Juice's pack",
    "bands": [
        {"band": 1, "min": 0, "max": 1, "sound": "sounds/perfect.ogg"},
        {"band": 2, "min": 1.25, "max": 2.5, "bundled": "clicks/tick.wav"},
        {"band": 3}
    ]
})"));
        // A custom theme (themes.cpp: colors as four doubles, flat otherwise).
        // (Out of CHECK: MSVC can't turn a raw string with \" in it into the macro's text.)
        std::string const theme =
            R"({"name":"Midnight","extension":"midnight","accent":[0.11764705926179886,0.5647059082984924,1.0,1.0],"bg":[0.0,0.0,0.0,0.9399999976158142],"rounding":6.0,"bpm":128.0,"quote_replay":"\"Custom, and proud of it.\"","quote_replay_by":"-- probably","animated":true})";
        CHECK(sameAsMatjson(theme));
        // A bot settings preset and a render preset (flat objects).
        CHECK(sameAsMatjson(R"({"tps":240.0,"speedhack":0.5,"practiceFix":true,"respawnDelay":0.5,"name":"Showcase"})"));
        CHECK(sameAsMatjson(R"({"render_width":1920,"render_height":1080,"render_fps":60,"render_bitrate":"50M","render_codec":"h264_nvenc","render_extra_args":"-pix_fmt yuv420p","render_volume":1.0})"));
        // A .fwac (a macro's Calculate results, framewindow.cpp's toJson).
        std::string fwac = R"({"version": 1, "tps": 240.0, "level": "The \"Hard\" Level", "replay": "x", "measured": 2, "skipped": 0, "desynced": 0, "marks": [)";
        for (int i = 0; i < 2000; i++)
            fwac += std::string(i ? "," : "") +
                    R"({"frame": )" + std::to_string(51 + i * 7) +
                    R"(, "window": 1, "low": -80, "high": 62, "clampedByNeighbour": false, "subframe": 1.4299999475479126, "percent": 0.17455485463142395, "gamemode": "C", "suggestion": 0.0})";
        fwac += R"(], "messages": [{"frame": 12, "text": "desynced [here]"}]})";
        CHECK(sameAsMatjson(fwac));
        // An Assistant Access request.
        CHECK(sameAsMatjson(R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"tick_probe","arguments":{"frames":[1,2,3],"x":1.5e2,"opts":{"deep":{"er":[{"a":null}]}}}}})"));
    }

    // Too many values: refused before matjson makes them (about 100 bytes
    // each). A band pack's list of zeros, 32 MB unpacked from a zip of about
    // 32 KB, would take gigabytes. Counted as every [, { and , outside a
    // string: matjson never makes more values than that plus one.
    {
        cases++;
        std::string zeros = "{\"a\":[";
        while (zeros.size() < (std::size_t{32} << 20))
            zeros += "0,0,0,0,0,0,0,0,";
        zeros += "0]}";
        auto const t0 = std::chrono::steady_clock::now();
        CHECK(check(zeros, stodRule()) == "it has too many values in it");
        CHECK(check(zeros, fromCharsRule()) == "it has too many values in it");
        CHECK(!parse(zeros));
        auto const ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(ms < 4000);
        // The limit itself: an array of exactly kMaxValues counted passes (its
        // [ and the commas between its kMaxValues zeros), one more is refused.
        std::string at = "[0";
        for (std::size_t k = 1; k < kMaxValues; ++k)
            at += ",0";
        at += "]";
        CHECK(passesBoth(at));
        std::string const over = "[0," + at.substr(1);
        CHECK(!passes(over, stodRule()) && !passes(over, fromCharsRule()));
        // An object counts the same way: its members after the first follow
        // a comma.
        std::string members = "{\"k\":0";
        for (std::size_t k = 1; k < kMaxValues; ++k)
            members += ",\"k\":0";
        members += "}";
        CHECK(passesBoth(members));
        CHECK(!passesBoth("[" + members + "]"));
        // Commas in a string aren't values.
        std::string const inString = "[\"" + std::string(std::size_t{2} << 20, ',') + "\"]";
        CHECK(passesBoth(inString));
        CHECK(sameAsMatjson(inString));
        // A real text far under it.
        CHECK(passesBoth("[1,2,{\"a\":[3,4]},\"5,6\"]"));
    }

    // A long macro's own Calculate results (.fwac), as framewindow.cpp's
    // toJson writes them: 30,000 marks with every field it writes (41 values
    // a mark, 1.23 million in all). The usual limit refused it (two
    // independent reviews: the macro then showed no windows, and the next
    // Save deleted the file). sized(), which fromJson reads with, takes it,
    // with the spaces toJson writes and without them, and still refuses a
    // list of zeros as big. Its limit is one value for every 8 bytes, never
    // under the usual one.
    {
        cases++;
        CHECK(sized(0).maxValues == kMaxValues && sized(std::size_t{8} << 20).maxValues == kMaxValues);
        CHECK(sized(std::size_t{64} << 20).maxValues == (std::size_t{8} << 20));
        CHECK(sized(100).maxDepth == kMaxDepth && sized(100).stodDecimals == kStodDecimals);
        auto mark = [](int i) {
            return matjson::makeObject({
                {"frame", static_cast<int64_t>(51 + i * 7)},
                {"window", static_cast<int64_t>(1 + i % 15)},
                {"low", static_cast<int64_t>(-80 + i % 13)},
                {"high", static_cast<int64_t>(62 - i % 11)},
                {"clampedByNeighbour", i % 5 == 0},
                {"unbounded", false},
                {"wide", false},
                {"subframe", 1.4299999475479126},
                {"hidden", false},
                {"player2", i % 2 == 1},
                {"release", i % 3 == 0},
                {"desynced", false},
                {"percent", 0.17455485463142395 + i * 1e-5},
                {"cbf", true},
                {"bufferAssisted", false},
                {"setupGroup", false},
                {"gamemode", std::string("C")},
                {"setupLow", static_cast<int64_t>(0)},
                {"setupHigh", static_cast<int64_t>(0)},
                {"hz", static_cast<int64_t>(168)},
                {"solid", true},
                {"holes", static_cast<int64_t>(0)},
                {"saturatedLow", false},
                {"saturatedHigh", false},
                {"splitWindow", false},
                {"splitShift", static_cast<int64_t>(0)},
                {"splitChecked", false},
                {"x", 72.72827911376953 + i},
                {"y", 460.9728088378906},
                {"dependent", 0.0},
                {"dependentMin", 0.0},
                {"dependentMax", 0.0},
                {"suggestion", 0.0},
                {"suggestAlignments", static_cast<int64_t>(0)},
                {"suggestCoverage", 0.0},
                {"manual", false},
                {"hadAuto", false},
                {"autoWindow", static_cast<int64_t>(0)},
                {"autoSubframe", 0.0},
                {"autoCbf", false},
            });
        };
        constexpr int kMarks = 30000;
        std::string pretty, compact;
        {
            std::vector<matjson::Value> marks;
            marks.reserve(kMarks);
            for (int i = 0; i < kMarks; i++)
                marks.push_back(mark(i));
            auto root = matjson::makeObject({
                {"version", static_cast<int64_t>(1)},
                {"tps", 240.0},
                {"level", std::string("A very long level")},
                {"replay", std::string("A very long macro")},
                {"measured", static_cast<int64_t>(kMarks)},
                {"skipped", static_cast<int64_t>(0)},
                {"desynced", static_cast<int64_t>(0)},
                {"marks", matjson::Value(marks)},
                {"messages", matjson::Value(std::vector<matjson::Value>{})},
            });
            pretty = root.dump();  // as toJson writes it
            compact = root.dump(matjson::NO_INDENTATION);
        }
        std::printf("jsonguard: a .fwac of %d marks is %zu bytes (%zu without spaces)\n", kMarks, pretty.size(),
                    compact.size());
        for (std::string const* t : {&pretty, &compact}) {
            CHECK(check(*t, fromCharsRule()) == "it has too many values in it");  // what the review found
            Options o = sized(t->size());
            CHECK(o.maxValues > kMaxValues);
            CHECK(check(*t, o).empty());
            o.stodDecimals = true;
            CHECK(check(*t, o).empty());
        }
        {
            auto const parsed = parse(pretty, sized(pretty.size()));
            CHECK(parsed.isOk());
            if (parsed.isOk()) {
                auto const& root = parsed.unwrap();
                CHECK(root["marks"].size() == static_cast<std::size_t>(kMarks));
                CHECK(root["marks"][kMarks - 1]["frame"].asInt().unwrapOr(0) == 51 + (kMarks - 1) * 7);
                CHECK(root["marks"][0]["x"].asDouble().unwrapOr(0.0) == 72.72827911376953);
            }
        }
        // A list of zeros the size of the pretty one: refused under sized().
        std::string zeros = "[0";
        while (zeros.size() < pretty.size())
            zeros += ",0";
        zeros += "]";
        CHECK(check(zeros, sized(zeros.size())) == "it has too many values in it");
        // sized()'s edge, on a 12 MB text: values at one for every 8 bytes
        // pass, and one more value in the same number of bytes doesn't.
        std::size_t const n = std::size_t{3} << 19;  // 1,572,864 values, past kMaxValues
        std::size_t const size = n * kBytesPerValue;
        std::string edge = "[0";
        for (std::size_t k = 1; k < n; ++k)
            edge += ",0";
        std::string over = edge + ",0";
        edge.append(size - edge.size() - 1, ' ');
        edge += "]";
        over.append(size - over.size() - 1, ' ');
        over += "]";
        CHECK(edge.size() == size && over.size() == size);
        CHECK(check(edge, sized(edge.size())).empty());
        CHECK(check(over, sized(over.size())) == "it has too many values in it");
        CHECK(check(edge) == "it has too many values in it");  // and the usual limit refuses both
    }

    // Quick on a big text: one pass, no copies (the value limit off: this
    // text has about 1.3 million).
    {
        cases++;
        std::string big = "[";
        while (big.size() < (std::size_t{16} << 20))
            big += R"({"frame":123456,"x":1234.5678,"y":-0.001953125,"s":"a \"[{\" b","on":true},)";
        big += "0]";
        auto unlimited = [](Options o) {
            o.maxValues = static_cast<std::size_t>(-1);
            return o;
        };
        auto const t0 = std::chrono::steady_clock::now();
        bool const ok = passes(big, unlimited(stodRule())) && passes(big, unlimited(fromCharsRule()));
        auto const ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(ok);
        CHECK(ms < 4000);
        std::printf("jsonguard: %zu MB checked twice in %lld ms\n", big.size() >> 20, static_cast<long long>(ms));
    }

    if (fails) {
        std::printf("jsonguard: %d of the checks in %d cases FAILED\n", fails, cases);
        return 1;
    }
    std::printf("jsonguard: all %d cases pass\n", cases);
    return 0;
}
