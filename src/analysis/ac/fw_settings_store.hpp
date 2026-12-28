#pragma once

// Saving and loading the frame-window analyzer's settings
// (SLSettings::get()->frameWindow, anticroom's FrameWindowSettings in shim.hpp).
//
// shim.hpp's SLValue deliberately leaves persistence to GucciBot. Since build
// -bz nothing did it, so every Calculate setting went back to its default on
// each launch. This is that missing half: every field the analyzer reads is in
// one of the tables in fw_settings_store.cpp, as (saved key, member pointer,
// lowest, highest), and load() and save() walk the tables, so a field that is
// in a table cannot be loaded and then forgotten on save, or the other way
// round. The same limits bound the menu's controls (see limits()), so what the
// menu allows and what a load accepts are one set of numbers.
//
// Keys are fwac_<field>. That is the prefix the pre-bz build saved these same
// fields under, so a player's settings from that build come back as they were.
// The plain fw_ prefix is not free: the old GucciBot analyzer (removed
// 2026-09-20) left fw_recovery_range, fw_tiers, fw_circle_skin and others in
// saved.json with different meanings and formats.

#include "analysis/ac/fw_import_rules.hpp"
#include "analysis/ac/shim.hpp"

#include <matjson.hpp>

#include <cstdint>
#include <string>
#include <string_view>

namespace gucci::fwstore {

    // Lowest and highest value a numeric setting may hold.
    template <typename T>
    struct Limits {
        T lo;
        T hi;
    };

    Limits<int> limits(int FrameWindowSettings::* member);
    Limits<int64_t> limits(int64_t FrameWindowSettings::* member);
    Limits<float> limits(float FrameWindowSettings::* member);
    Limits<double> limits(double FrameWindowSettings::* member);

    // Reads every stored field (and the bands) into SLSettings, clamped.
    // Missing keys keep the struct's defaults. Run once at mod load.
    void load();

    // Clamps every field into its limits and writes all of them, bands too.
    // Cheap (Geode keeps saved values in memory until the game closes), so
    // the menu calls it after any change rather than tracking which field.
    void save();

    // Everything back to anticroom's defaults (bands included), then saved.
    void resetAll();

    // GucciBot (2026-12-27): the total difficulty (visual/meter.hpp) compares
    // one level with another, so its windows are counted at least as the
    // defaults count them: the same inputs, and as far each way and ahead, in
    // seconds, as at 240 TPS. Whether the settings do that already:
    bool enoughForTotal(double tps);
    // And until putBack() they do. save() goes on writing the player's own.
    void holdForTotal(double tps);
    void putBack();

    // Calculate's presets (GucciBot, 2026-10-23, after anticroom's
    // antics-counter: beta.4's Accuracy, beta.7's Absolute, and no Fast):
    // how strictly a shift is judged. A preset sets only the algorithm, the
    // recovery window and Check past next input; everything else stays where
    // the player put it. Balanced is the defaults, the strict count.
    inline constexpr int kPresetCount = 3;
    inline constexpr char const* kPresetNames[kPresetCount] = {"Balanced", "Accuracy", "Absolute"};

    // Sets a preset's fields, then saves.
    void applyPreset(int preset);

    // The preset the settings match, or -1 (Custom). Worked out each time
    // rather than stored, so it can't go stale.
    int matchingPreset();

    // Only the bands back to their defaults, then saved.
    void resetBands();

    // Largest window a band edge may be set to (the smallest is 0). Edges
    // can be decimals since 2026-10-23, kept to 4 places.
    inline constexpr int kBandWindowMax = 999;

    // gucci_test_set (mcp/test_settings.cpp): one stored field by its saved
    // key, as the page's row sets it - into SLSettings, clamped as load()
    // clamps it, and written under its key. "fwac_tiers" takes the bands as
    // the JSON text they are saved as. setOne returns an error to show, or ""
    // when it was set; getOne returns null for a key that isn't stored here.
    std::string setOne(std::string const& key, matjson::Value const& value);
    matjson::Value getOne(std::string const& key);

    // ---- Import and export (GucciBot, 2026-11-29, Denis's ask)
    //
    // Every Calculate setting as one JSON text, to share (the clipboard, for
    // Discord) or keep (a file), and back. It holds every key the tables in
    // fw_settings_store.cpp load and save, the bands as a list, and Default
    // Look's two switches (kept on GucciEngine, not here): everything the
    // Calculate page saves but the Advanced card's speed and debug settings
    // (fwio::kLocalOnly), which stay on the device and which an import leaves
    // as they are. No mod name in it (the GBot disguise):
    //
    //   {"kind": "Calculate settings", "format": 1, "version": "v2.0.2",
    //    "settings": {"fwac_enabled": true, ..., "fwac_tiers": [{...}, ...]}}

    // The text. indent is matjson's: NO_INDENTATION is one line (the
    // clipboard), 4 one setting a line (a file). count, when given, gets how
    // many settings it holds (the bands count as one).
    std::string exportText(int indent, int* count = nullptr);

    // Why a text can't be imported (fw_import_rules.hpp, which the offline
    // tests check): None, Empty, TooLong, NotJson, NotSettings.
    using ImportError = fwio::Error;

    // What an import would do, worked out against the settings as they are.
    // Making one changes nothing.
    struct ImportPlan {
        ImportError error = ImportError::None;
        int changed = 0;            // settings it changes (the bands count as one)
        bool bandsChanged = false;
        int unknown = 0;            // keys this version doesn't have: skipped
        int unreadable = 0;         // known keys with the wrong kind of value: left as they are
        int clamped = 0;            // numbers outside the limits: set to the nearest allowed value
        int localOnly = 0;          // Advanced's speed and debug settings in the text: left as they are
        FrameWindowSettings next;   // every setting as it would be
        bool defaultLook = false;
        bool defaultLookBells = false;
    };

    // Reads a text exportText made. A key it doesn't have keeps its value;
    // a key this version doesn't know is skipped; a number is clamped to the
    // limits load() uses, a band as load() clamps it.
    ImportPlan planImport(std::string_view text);

    // Puts a plan (one without an error) in place and saves everything.
    void applyImport(ImportPlan const& plan);

} // namespace gucci::fwstore
