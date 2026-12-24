#pragma once

// GucciBot (2026-12-22): Calculate's presets (its Presets card): one for speed
// and one for accuracy (DenisGMD's ask), Nigel's own settings, and the way
// back to the normal count. Each is the text Export to file writes, and a
// press reads it as Import from file does (fwstore::planImport, then the same
// question), so a preset goes by the same rules as anyone's file. The offline
// suite loads every one (tools/run_fwio_tests.cpp).
//
// Speed, Accuracy and Defaults hold the same settings, all the ones that
// change what a run counts or how closely it looks, so pressing one after
// another leaves nothing of the last one behind. None of the three touches the
// look (bands, colors, markers, sounds). Advanced's speed settings (Turbo, the
// budgets) are in none of them: a settings text never carries those
// (fwio::kLocalOnly).

#include <matjson.hpp>

#include <algorithm>
#include <string>
#include <string_view>

namespace gucci::fwpresets {

    // The defaults with the four settings of DenisGMD's everyday file that save
    // time. About half the work or less, and the same tight windows (measured on
    // Stereo Madness, Can't Let Go and Hexagon Force). What each one trades:
    // - Search distance 10 and Max window 11 (14 and off): a window over 10 frames
    //   shows as 11+. The default bands end at 10, so markers and L* stay the same.
    //   With bands that go further, both go further too (countLimits, below).
    // - Faster sub-tick search on: it can step over a gap inside a window that's
    //   smaller than a frame, and that window comes out wider (seen once, below).
    // - Suggestions off: suspicious clicks get none. No count changes.
    // A shorter Horizon would save time too, but it misses late deaths: at 240 ticks
    // a 9-frame window came out as 19 and a 6-frame one as 20.
    inline constexpr std::string_view kSpeed = R"json({"kind": "Calculate settings", "format": 1, "settings": {
"fwac_subframe_probe": true, "fwac_cbf_tick_ground": true, "fwac_subframe_bisect": true,
"fwac_fast_subtick": true, "fwac_subframe_all": false, "fwac_joint_setup_sweep": true,
"fwac_setup_across_releases": false, "fwac_entry_sweep": false, "fwac_full_range_sweep": false,
"fwac_check_past_next": false, "fwac_two_player_fixes2": true, "fwac_ship_steering": true,
"fwac_subtick_off_tick_edges": false, "fwac_steer_subtick_merge": false, "fwac_test_ship_releases": true,
"fwac_test_dash_releases": true,
"fwac_test_all_releases": false, "fwac_orb_aware_skip": true, "fwac_dependent_search": false,
"fwac_suggest": false, "fwac_algorithm": 0, "fwac_sweep_range": 10, "fwac_max_window": 11,
"fwac_max_frames": 480, "fwac_slack": 2, "fwac_recovery_range": 2, "fwac_steer_reaction": 100,
"fwac_cbf_readout_threshold": 4, "fwac_subframe_scan_percent": 5, "fwac_tight_threshold": 4,
"fwac_suggest_below": 2, "fwac_suggest_z": 3, "fwac_cbf_input_hz": 24000
}})json";

    // The defaults with the five settings of DenisGMD's careful file that look
    // closer. Two to six times the work in the same measurements:
    // - Horizon 1000 (480): with the next input far off, a test runs on for 4
    //   seconds instead of 2, so a later death counts.
    // - Sub-tick windows for inputs of up to 12 frames (4), and the corner shows them
    //   all: a count of 11 can really be 10.02, which belongs in the 9-10 band.
    // - Sub-tick steps of 3% of a frame (5%): smaller gaps are found.
    // - 240000 sub-ticks a second (24000): decimals to a thousandth, at no cost.
    // His file also has Faster sub-tick search on and stops at 13 frames. Those save
    // time, so they're left out: on Hexagon Force (frame 3596) a click 5.94 to 5.97
    // frames early dies and one 6.00 to 6.05 early lives. The careful search stops at
    // that gap (6.048), the faster one steps over it (6.158).
    inline constexpr std::string_view kAccuracy = R"json({"kind": "Calculate settings", "format": 1, "settings": {
"fwac_subframe_probe": true, "fwac_cbf_tick_ground": true, "fwac_subframe_bisect": true,
"fwac_fast_subtick": false, "fwac_subframe_all": false, "fwac_joint_setup_sweep": true,
"fwac_setup_across_releases": false, "fwac_entry_sweep": false, "fwac_full_range_sweep": false,
"fwac_check_past_next": false, "fwac_two_player_fixes2": true, "fwac_ship_steering": true,
"fwac_subtick_off_tick_edges": false, "fwac_steer_subtick_merge": false, "fwac_test_ship_releases": true,
"fwac_test_dash_releases": true,
"fwac_test_all_releases": false, "fwac_orb_aware_skip": true, "fwac_dependent_search": false,
"fwac_suggest": true, "fwac_algorithm": 0, "fwac_sweep_range": 14, "fwac_max_window": 0,
"fwac_max_frames": 1000, "fwac_slack": 2, "fwac_recovery_range": 2, "fwac_steer_reaction": 100,
"fwac_cbf_readout_threshold": 12, "fwac_subframe_scan_percent": 3, "fwac_tight_threshold": 12,
"fwac_suggest_below": 2, "fwac_suggest_z": 3, "fwac_cbf_input_hz": 240000
}})json";

    // Everything Export writes, from Nigel's own settings on 2026-12-22. He counts
    // with the defaults; the look is his. His band sounds are the mod's own bells, so
    // no file of his is named.
    inline constexpr std::string_view kNigels = R"json({"kind": "Calculate settings", "format": 1, "settings": {
"fwac_enabled": true, "fwac_subframe_probe": true, "fwac_cbf_whole_markers": true,
"fwac_cbf_tick_ground": true, "fwac_lstar_use_nerve": true, "fwac_lstar_use_fatigue": true,
"fwac_lstar_use_cps": true, "fwac_subframe_bisect": true, "fwac_fast_subtick": false,
"fwac_subframe_all": false, "fwac_joint_setup_sweep": true, "fwac_setup_across_releases": false,
"fwac_entry_sweep": false, "fwac_show_setup_range": true, "fwac_mark_setup_varying": false,
"fwac_setup_hold_modes": true, "fwac_show_hz": true, "fwac_analysis_visuals": true,
"fwac_lock_camera": true, "fwac_hide_spawn": true, "fwac_leg_trail": false, "fwac_full_range_sweep": false,
"fwac_check_past_next": false, "fwac_two_player_fixes2": true, "fwac_ship_steering": true,
"fwac_subtick_off_tick_edges": false, "fwac_steer_subtick_merge": false, "fwac_test_ship_releases": true,
"fwac_test_dash_releases": true,
"fwac_test_all_releases": false, "fwac_orb_aware_skip": true, "fwac_show_markers": true,
"fwac_show_desynced": false, "fwac_show_timing": true, "fwac_show_hud": true, "fwac_play_sounds": true,
"fwac_circle_skin": false, "fwac_lstar_enabled": true, "fwac_lstar_hud": true,
"fwac_dependent_search": false, "fwac_suggest": true, "fwac_label_releases": true, "fwac_algorithm": 0,
"fwac_sweep_range": 14, "fwac_max_window": 0, "fwac_max_frames": 480, "fwac_slack": 2,
"fwac_recovery_range": 8, "fwac_steer_reaction": 100, "fwac_cbf_readout_threshold": 4,
"fwac_subframe_scan_percent": 5, "fwac_tight_threshold": 4, "fwac_subframe_decimals": 2,
"fwac_label_window": 1, "fwac_label_test_count": 1, "fwac_suggest_below": 2, "fwac_suggest_z": 3,
"fwac_cbf_input_hz": 24000, "fwac_lstar_respawn": 0, "fwac_lstar_target": 86400,
"fwac_lstar_nerve": 0.0016520833717346, "fwac_lstar_fatigue": 0.0002727763242154,
"fwac_lstar_cps": 0.2784421686721826, "fwac_sound_volume": 1, "fwac_marker_radius": 11,
"fwac_marker_scale": 0.5, "fwac_circle_dot": 5, "fwac_circle_per_frame": 2.2, "fwac_circle_max": 60,
"fwac_hud_scale": 0.6, "fwac_lstar_hud_scale": 0.5, "fwac_label_cbf": 0, "fwac_ring_width": 2,
"fw_default_look": true, "fw_default_look_bells": true,
"fwac_tiers": [
 {"id": 1, "min": 0, "max": 1, "text": "", "audio": "fw_1.wav", "hud": true, "shape": 0, "fill": 2,
  "sides": 5, "corner": 0, "noborder": false, "stroke": 2.2, "sizescale": 1, "r": 0.996, "g": 0.31,
  "b": 0.314, "a": 1, "image": "", "pulsemarker": false, "pulsetext": false, "pulsescale": 1.4,
  "pulsein": 0.08, "pulsehold": 0.12, "pulseout": 0.25},
 {"id": 2, "min": 2, "max": 2, "text": "", "audio": "fw_2.wav", "hud": true, "shape": 0, "fill": 2,
  "sides": 5, "corner": 0, "noborder": false, "stroke": 2.2, "sizescale": 1, "r": 1, "g": 0.702,
  "b": 0.333, "a": 1, "image": "", "pulsemarker": false, "pulsetext": false, "pulsescale": 1.4,
  "pulsein": 0.08, "pulsehold": 0.12, "pulseout": 0.25},
 {"id": 3, "min": 3, "max": 3, "text": "", "audio": "fw_3.wav", "hud": true, "shape": 0, "fill": 2,
  "sides": 5, "corner": 0, "noborder": false, "stroke": 2.2, "sizescale": 1, "r": 0.992, "g": 0.996,
  "b": 0.471, "a": 1, "image": "", "pulsemarker": false, "pulsetext": false, "pulsescale": 1.4,
  "pulsein": 0.08, "pulsehold": 0.12, "pulseout": 0.25},
 {"id": 4, "min": 4, "max": 4, "text": "", "audio": "fw_4.wav", "hud": true, "shape": 0, "fill": 2,
  "sides": 5, "corner": 0, "noborder": false, "stroke": 2.2, "sizescale": 1, "r": 0.996, "g": 0.996,
  "b": 0.996, "a": 1, "image": "", "pulsemarker": false, "pulsetext": false, "pulsescale": 1.4,
  "pulsein": 0.08, "pulsehold": 0.12, "pulseout": 0.25},
 {"id": 5, "min": 5, "max": 6, "text": "", "audio": "fw_5_6.wav", "hud": true, "shape": 0, "fill": 2,
  "sides": 5, "corner": 0, "noborder": false, "stroke": 2.2, "sizescale": 1, "r": 0.545, "g": 0.996,
  "b": 0.545, "a": 1, "image": "", "pulsemarker": false, "pulsetext": false, "pulsescale": 1.4,
  "pulsein": 0.08, "pulsehold": 0.12, "pulseout": 0.25},
 {"id": 6, "min": 7, "max": 8, "text": "", "audio": "fw_7_8.wav", "hud": true, "shape": 0, "fill": 2,
  "sides": 5, "corner": 0, "noborder": false, "stroke": 2.2, "sizescale": 1, "r": 0.553, "g": 0.78,
  "b": 0.996, "a": 1, "image": "", "pulsemarker": false, "pulsetext": false, "pulsescale": 1.4,
  "pulsein": 0.08, "pulsehold": 0.12, "pulseout": 0.25},
 {"id": 7, "min": 9, "max": 10, "text": "", "audio": "fw_9_12.wav", "hud": true, "shape": 0, "fill": 2,
  "sides": 5, "corner": 0, "noborder": false, "stroke": 2.2, "sizescale": 1, "r": 0.471, "g": 0.467,
  "b": 0.996, "a": 1, "image": "", "pulsemarker": false, "pulsetext": false, "pulsescale": 1.4,
  "pulsein": 0.08, "pulsehold": 0.12, "pulseout": 0.25}
]
}})json";

    // The struct's own defaults (shim.hpp, FrameWindowSettings).
    inline constexpr std::string_view kDefaults = R"json({"kind": "Calculate settings", "format": 1, "settings": {
"fwac_subframe_probe": true, "fwac_cbf_tick_ground": true, "fwac_subframe_bisect": true,
"fwac_fast_subtick": false, "fwac_subframe_all": false, "fwac_joint_setup_sweep": true,
"fwac_setup_across_releases": false, "fwac_entry_sweep": false, "fwac_full_range_sweep": false,
"fwac_check_past_next": false, "fwac_two_player_fixes2": true, "fwac_ship_steering": true,
"fwac_subtick_off_tick_edges": false, "fwac_steer_subtick_merge": false, "fwac_test_ship_releases": true,
"fwac_test_dash_releases": true,
"fwac_test_all_releases": false, "fwac_orb_aware_skip": true, "fwac_dependent_search": false,
"fwac_suggest": true, "fwac_algorithm": 0, "fwac_sweep_range": 14, "fwac_max_window": 0,
"fwac_max_frames": 480, "fwac_slack": 2, "fwac_recovery_range": 2, "fwac_steer_reaction": 100,
"fwac_cbf_readout_threshold": 4, "fwac_subframe_scan_percent": 5, "fwac_tight_threshold": 4,
"fwac_suggest_below": 2, "fwac_suggest_z": 3, "fwac_cbf_input_hz": 24000
}})json";

    // GucciBot (2026-12-22): how far Speed counts, by the player's own bands. A
    // count that reaches Max window is kept as that many frames, and the bands, L*,
    // Copy info and Share my windows go by that number. With 11 and DenisGMD's bands
    // (his top one holds 9 to 12) every easy click landed in that band: on Can't Let
    // Go 77 clicks instead of 6, and an L* of 83.44 instead of 52.06. So Max window
    // goes one past the last window a shown band holds, never under 11, and it's off
    // when the bands reach the widest window the defaults can count. Search distance
    // is one less, up to the defaults' own: a click's room can all be on one side.
    // Every whole-frame count then comes out as the defaults' does, or stops where
    // no band is. DenisGMD's own files pair them so: 10 and 11 with bands to 10, 12
    // and 13 with bands to 12.
    struct CountLimits {
        int searchDistance;
        int maxWindow;  // 0 is off
    };

    inline constexpr int kDefaultSearch = 14;  // kDefaults' Search distance

    // One past the last window of `from` to `widest` frames that inBand holds (one
    // in a shown band), or `from` when it holds none of them.
    template <class InBand>
    int pastBands(int from, int widest, InBand&& inBand) {
        int past = from;
        for (int w = from; w <= widest; w++)
            if (inBand(w))
                past = w + 1;
        return past;
    }

    template <class InBand>
    CountLimits countLimits(InBand&& inBand) {
        int const widest = 2 * kDefaultSearch + 1;
        int const past = pastBands(11, widest, inBand);
        return {std::min(past - 1, kDefaultSearch), past > widest ? 0 : past};
    }

    struct Preset {
        char const* name;  // its button
        char const* from;  // in the question and the note after: "They come from the Speed preset."
        char const* hint;  // the sentence under the button; Speed's is hintFor's
        std::string_view text;
        bool named = false;  // for GucciBot's maker: not shown under the GBot disguise
        bool byBands = false;  // Speed: countLimits sets how far it counts
    };

    inline constexpr Preset kPresets[] = {
        {"Speed", "the Speed preset", "", kSpeed, false, true},
        {"Accuracy", "the Accuracy preset",
         "For final numbers: longer tests and finer sub-tick windows, but much slower.", kAccuracy},
        {"Nigel's", "Nigel's preset", "How Nigel has it, his look and bells included.", kNigels, true},
        {"Defaults", "the Defaults preset", "Back to the normal count, with your look left alone.", kDefaults},
    };

    // The text a press imports and the sentence under the button, for the bands as
    // they are now.
    template <class InBand>
    std::string textFor(Preset const& p, InBand&& inBand) {
        if (!p.byBands)
            return std::string(p.text);
        auto const lim = countLimits(inBand);
        auto root = matjson::parse(p.text).unwrapOr(matjson::Value::object());
        root["settings"]["fwac_sweep_range"] = lim.searchDistance;
        root["settings"]["fwac_max_window"] = lim.maxWindow;
        return root.dump(matjson::NO_INDENTATION);
    }

    template <class InBand>
    std::string hintFor(Preset const& p, InBand&& inBand) {
        if (!p.byBands)
            return p.hint;
        int const stop = countLimits(inBand).maxWindow;
        if (stop == 0)
            return "For a quick look: the same tight windows. Your bands hold wide windows too, so it saves less time.";
        return "For a quick look: the same tight windows, but anything over " + std::to_string(stop - 1) +
               " frames just shows as " + std::to_string(stop) + "+.";
    }

} // namespace gucci::fwpresets
