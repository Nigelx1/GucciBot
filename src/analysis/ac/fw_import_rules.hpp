#pragma once

// GucciBot (2026-11-29): the rules Calculate's settings import reads a text
// by (fwstore::exportText and planImport, fw_settings_store.cpp), apart from
// the settings themselves, so the offline tests check them
// (tools/run_fwio_tests.cpp). Only matjson, the standard library, the
// check in front of matjson::parse (tools/json_parse.hpp) and the text and
// file name checks (tools/utf8.hpp, tools/band_path.hpp) here.

#include "tools/band_path.hpp"
#include "tools/json_parse.hpp"
#include "tools/utf8.hpp"

#include <matjson.hpp>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace gucci::fwio {

    // What a settings text says it is (exportText writes these). No mod name
    // in it, for the GBot disguise.
    inline constexpr char const* kKind = "Calculate settings";
    inline constexpr int kFormat = 1;
    // A settings text is a few kilobytes; anything near this is something
    // else that was on the clipboard.
    inline constexpr std::size_t kMaxText = std::size_t{1} << 20;

    // The Advanced card's speed and debug settings stay on the device: they
    // suit the computer they were set on (a fast PC's budgets make a slower
    // one choppy) or are for finding bugs (Verbose log fills a log file), so
    // a settings text leaves them out and an import leaves them as they are
    // (found by an independent review). The card's other settings (what the
    // screen does during a run, the Experimental counting rules) travel.
    inline constexpr char const* kLocalOnly[] = {
        // Speed
        "fwac_turbo",
        "fwac_turbo_budget_ms",
        "fwac_adaptive_budget",
        "fwac_budget_share",
        "fwac_max_budget_ms",
        "fwac_budget_ms",
        "fwac_step_batch",
        "fwac_time_cap",
        // Debug
        "fwac_verbose",
        "fwac_analysis_overlay",
        "fwac_state_player_diff",
    };

    inline bool localOnly(std::string_view key) {
        for (char const* k : kLocalOnly)
            if (key == k)
                return true;
        return false;
    }

    // How many times a settings object has one of the keys above (planImport
    // counts them for its note). exportText doesn't write them and planImport
    // doesn't read them; neither makes a copy without them. A copy made with
    // matjson's set(), which looks through every key already in the object,
    // takes time that grows with the square of the keys, and a pasted text
    // under the 1 MB limit can hold 130,000 (found by an independent review).
    inline int countLocalOnly(matjson::Value const& settings) {
        int n = 0;
        for (auto const& v : settings)
            if (auto const key = v.getKey(); key && localOnly(*key))
                n++;
        return n;
    }

    enum class Error {
        None,
        Empty,        // nothing but spaces
        TooLong,      // far longer than any settings text
        NotJson,      // not JSON, or cut off
        NotSettings,  // JSON, but not this kind of text
    };

    struct Opened {
        Error error = Error::None;
        matjson::Value settings;  // the "settings" object, when error is None
    };

    // A parsed text's settings object, if it's this kind of text. root is
    // const: operator[] on a const object never adds the key it asks for.
    inline Opened settingsOf(matjson::Value const& root) {
        Opened o;
        if (!root.isObject() || root["kind"].asString().unwrapOr("") != kKind || !root["settings"].isObject()) {
            o.error = Error::NotSettings;
            return o;
        }
        o.settings = root["settings"];
        return o;
    }

    // The settings object of a text. A byte order mark (an editor's) and
    // spaces before it are skipped, and so are words around the braces (a
    // Discord message copied whole: "my settings: {...}"); anything but an
    // object of this kind that has a settings object is refused. Both reads go
    // through jsonguard::parse, so a text made to crash matjson (nested
    // thousands deep, or a decimal like 1e999 off Windows) is NotJson too.
    inline Opened open(std::string_view text) {
        if (text.substr(0, 3) == "\xEF\xBB\xBF")
            text.remove_prefix(3);
        auto const first = text.find_first_not_of(" \t\r\n");
        if (first == std::string_view::npos)
            return {Error::Empty, matjson::Value()};
        if (text.size() > kMaxText)
            return {Error::TooLong, matjson::Value()};
        if (auto parsed = jsonguard::parse(text.substr(first)); parsed.isOk())
            return settingsOf(std::move(parsed).unwrap());
        auto const from = text.find('{');
        auto const to = text.rfind('}');
        if (from != std::string_view::npos && to != std::string_view::npos && to > from) {
            if (auto inner = jsonguard::parse(text.substr(from, to - from + 1)); inner.isOk())
                return settingsOf(std::move(inner).unwrap());
        }
        return {Error::NotJson, matjson::Value()};
    }

    // What reading one setting found.
    enum class Got {
        Missing,     // not in the text: the setting keeps its value
        Read,
        Clamped,     // a number outside the limits, set to the nearest one inside
        Unreadable,  // the wrong kind of value: the setting keeps its value
    };

    inline Got readFlag(matjson::Value const& settings, std::string_view key, bool& out) {
        if (!settings.contains(key))
            return Got::Missing;
        auto const& v = settings[key];
        if (!v.isBool())
            return Got::Unreadable;
        out = v.asBool().unwrapOr(out);
        return Got::Read;
    }

    // A number for a setting that holds lo to hi; whole: only whole numbers
    // (5 and 5.0, not 5.5). out is left alone unless it's Read or Clamped.
    inline Got readNumber(matjson::Value const& settings, std::string_view key, double lo, double hi, bool whole,
                          double& out) {
        if (!settings.contains(key))
            return Got::Missing;
        auto const& v = settings[key];
        if (!v.isNumber())
            return Got::Unreadable;
        double const d = v.asDouble().unwrapOr(std::nan(""));
        if (!std::isfinite(d) || (whole && d != std::floor(d)))
            return Got::Unreadable;
        out = std::clamp(d, lo, hi);
        return d < lo || d > hi ? Got::Clamped : Got::Read;
    }

    // A number for a float setting that holds lo to hi, compared as the float
    // it becomes. The text holds a float written short (0.1 for 0.1f), and the
    // double 0.1 is a hair under the float 0.1f, so a double compare called a
    // setting at its 0.1 minimum out of range (found by an independent review).
    inline Got readFloat(matjson::Value const& settings, std::string_view key, float lo, float hi, float& out) {
        if (!settings.contains(key))
            return Got::Missing;
        auto const& v = settings[key];
        if (!v.isNumber())
            return Got::Unreadable;
        double const d = v.asDouble().unwrapOr(std::nan(""));
        if (!std::isfinite(d))
            return Got::Unreadable;
        // Past a float's range is past any limit: brought inside it first, as
        // a double to float cast of a bigger number isn't defined.
        float const f = static_cast<float>(std::clamp(d, -static_cast<double>(FLT_MAX), static_cast<double>(FLT_MAX)));
        out = std::clamp(f, lo, hi);
        return f < lo || f > hi ? Got::Clamped : Got::Read;
    }

    // The most bands a settings text brings in, and the most the menu's Add
    // band makes. Found by an independent review: nothing limited them, and
    // a text under the 1 MB limit can hold 349,000 empty bands. Each band is
    // a row the Bands card draws every frame, a row of the level's legend,
    // and about 25 values every save writes, so that many would freeze the
    // game and could run a phone out of memory (the review's estimate, not
    // measured). The default has 7 bands and a band pack holds 64. A text
    // with more brings none: its bands count as unreadable.
    inline constexpr std::size_t kMaxBands = 256;

    // A band's label is cut to this many bytes, where a character starts:
    // it's drawn over every marker in the band and on the legend, and a text
    // could hold one of a million characters.
    inline constexpr std::size_t kMaxBandLabel = 200;

    // The bands in a JSON text (a settings text's list, dumped, or the string
    // saved.json holds) when it's a list of 1 to maxBands of them, through
    // jsonguard::parse. loadTiers reads a settings text's with kMaxBands and
    // saved.json's with no limit, so bands made before the limit stay.
    inline std::optional<matjson::Value> bandList(std::string_view text, std::size_t maxBands) {
        auto parsed = jsonguard::parse(text);
        if (!parsed.isOk())
            return std::nullopt;
        auto list = std::move(parsed).unwrap();
        if (!list.isArray() || list.size() == 0 || list.size() > maxBands)
            return std::nullopt;
        return std::optional<matjson::Value>(std::move(list));
    }

    // A band's text, legend group, sound or picture as loadTiers reads it
    // from a settings text (or saved.json): empty when it isn't UTF-8, or has
    // a control character in it (bandpath::hasControl; the band editor's own
    // fields take none). The
    // sound's and the picture's names become file paths, and on Windows a
    // path made from text that isn't UTF-8 throws and closes the game (found
    // by an independent review: JSON's escape for half of a surrogate pair is
    // enough, see tools/utf8.hpp). Empty is what a band without one has: the
    // Bells, the shape, the window as its label. (A settings text's sound
    // and picture go through bandFile, which checks this too.)
    inline std::string bandText(std::string s) {
        return utf8::valid(s) && !bandpath::hasControl(s) ? s : std::string();
    }

    // A band's sound or picture as loadTiers reads it from a settings text:
    // named as a text names it (bandpath::sharedName: a bell an older build
    // saved as a full path into the save folder's fw_assets is the bell's own
    // name, fw_1.wav), then kept only when it names a file in the mod's own
    // folders (bandpath::inModFolders), spelled the way the mod names a
    // band's file itself (bandpath::modsOwnName: bands/x.ogg, a sound pack's
    // bands/<pack>/x.ogg, or for a sound a bell, fw_default.mp3 or a clip
    // for a window, byte for byte), of the kind it's for (bandpath::ofKind:
    // a sound an ogg, mp3 or wav, a picture a png or jpg, as the band
    // editor's pickers take them), else empty, as a band without one. The
    // text can be anyone's, and a path in it was opened as it was: a network
    // one (\\host\share\a.png) connected to that computer on Windows each
    // time a marker was drawn or a sound played; any file in the mod's
    // folders could be a picture, the mod's own 106 MB avcodec-62.dll
    // included, read whole at every marker; and any sound the mod comes with
    // could be a band's, its songs included, which FMOD decodes whole (found
    // by independent reviews; tools/band_path.hpp says more). saved.json's
    // are the player's own and keep any path the band editor took
    // (bandText), but the mod never opens a network one, or a file of the
    // wrong kind or over 32 MB (bandpath::networkOrDevice, ofKind and
    // openable, where each file is opened).
    inline std::string bandFile(std::string s, bandpath::Kind kind) {
        s = bandpath::sharedName(s);
        return bandpath::inModFolders(s) && bandpath::modsOwnName(s, kind) && bandpath::ofKind(s, kind) ? s
                                                                                                        : std::string();
    }

    // A float as the shortest decimal that reads back as the same float
    // (0.08, not 0.07999999821186066), so a settings text stays short.
    // snprintf and strtod read the same decimal point whatever the locale.
    inline double shortFloat(float f) {
        if (!std::isfinite(f))
            return 0.0;
        double const d = f;
        for (int digits = 1; digits <= 9; ++digits) {
            char buf[48];
            std::snprintf(buf, sizeof buf, "%.*g", digits, d);
            double const r = std::strtod(buf, nullptr);
            if (static_cast<float>(r) == f)
                return r;
        }
        return d;
    }

} // namespace gucci::fwio
