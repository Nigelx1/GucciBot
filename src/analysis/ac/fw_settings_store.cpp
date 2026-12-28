// See fw_settings_store.hpp. Written fresh for GucciBot (2026-10); the
// limits are the ones anticroom's own settings tab clamps to (the Silicate
// fork, src/ui/manager.cpp, the Frame Windows tab) wherever it sets one.

#include "analysis/ac/fw_settings_store.hpp"

#include "analysis/ac/framewindow.hpp"
#include "analysis/ac/lstar.hpp"
#include "tools/band_path.hpp"
#include "tools/json_parse.hpp"
#include "tools/utf8.hpp"

#include <Geode/Geode.hpp>
#include <matjson.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace geode::prelude;

namespace gucci::fwstore {

    namespace {

        using FW = FrameWindowSettings;
        using FWA = FrameWindowAnalyzer;

        template <typename T>
        struct Field {
            char const* key;
            T FW::* member;
            T lo;
            T hi;
            // GucciBot (2026-11-16): a key added after 2.0's betas is written
            // only once it's been changed (it differs from the default, or a
            // value for it is already saved), so a player who never touches
            // it keeps a settings file byte for byte as it was.
            bool sparse = false;
        };

        struct Flag {
            char const* key;
            bool FW::* member;
        };

        // Every bool the analyzer, the hooks or the renderer reads.
        //
        // Deliberately not stored, because nothing reads them: showLabels and
        // showTotals (anticroom's struct carries them, the analyzer never
        // looks at them). And labelApply / labelTest, which are not settings
        // at all: in anticroom's menu they are buttons wired through change-callbacks;
        // the Calculate page calls applyLabel() and testPlayhead() directly.
        constexpr Flag kFlags[] = {
            {"fwac_enabled", &FW::enabled},
            {"fwac_subframe_probe", &FW::subframeProbe},
            {"fwac_cbf_whole_markers", &FW::cbfWholeMarkers},
            {"fwac_cbf_tick_ground", &FW::cbfTickGround},
            {"fwac_lstar_use_nerve", &FW::lstarUseNerve},
            {"fwac_lstar_use_fatigue", &FW::lstarUseFatigue},
            {"fwac_lstar_use_cps", &FW::lstarUseCps},
            {"fwac_subframe_bisect", &FW::subframeBisect},
            {"fwac_fast_subtick", &FW::fastSubtick},
            {"fwac_subframe_all", &FW::subframeAll},
            {"fwac_joint_setup_sweep", &FW::jointSetupSweep},
            // GucciBot (2026-12-20): its groups across releases, a key of its
            // own so the sweep's own switch keeps its saved value (on by
            // default, which platformer's groups have always used).
            {"fwac_setup_across_releases", &FW::setupAcrossReleases},
            {"fwac_entry_sweep", &FW::entrySweep},
            {"fwac_show_setup_range", &FW::showSetupRange},
            {"fwac_mark_setup_varying", &FW::markSetupVarying},
            {"fwac_setup_hold_modes", &FW::setupHoldModes},
            {"fwac_show_hz", &FW::showHzReadout},
            {"fwac_analysis_visuals", &FW::analysisVisuals},
            {"fwac_lock_camera", &FW::lockCamera},
            {"fwac_hide_spawn", &FW::hideSpawnEffects},
            {"fwac_leg_trail", &FW::legTrail},
            {"fwac_adaptive_budget", &FW::adaptiveBudget},
            {"fwac_full_range_sweep", &FW::fullRangeSweep},
            {"fwac_check_past_next", &FW::checkPastNextInput},
            // A new key (2026-11-10): saves from before -bs held false, the old
            // default, and a saved value loads over the default.
            {"fwac_two_player_fixes2", &FW::twoPlayerFixes},
            {"fwac_ship_steering", &FW::shipSteering},
            {"fwac_subtick_off_tick_edges", &FW::subtickOffTickEdges},
            {"fwac_steer_subtick_merge", &FW::steerSubtickMerge},
            {"fwac_test_dash_releases", &FW::testDashReleases},
            {"fwac_test_ship_releases", &FW::testShipReleases},
            {"fwac_test_all_releases", &FW::testAllReleases},
            {"fwac_orb_aware_skip", &FW::orbAwareReleaseSkip},
            {"fwac_verbose", &FW::verbose},
            {"fwac_analysis_overlay", &FW::analysisOverlay},
            {"fwac_state_player_diff", &FW::statePlayerDiff},
            {"fwac_show_markers", &FW::showMarkers},
            {"fwac_show_desynced", &FW::showDesynced},
            {"fwac_show_timing", &FW::showTiming},
            {"fwac_show_hud", &FW::showHud},
            {"fwac_play_sounds", &FW::playSounds},
            {"fwac_circle_skin", &FW::circleSkin},
            {"fwac_lstar_enabled", &FW::lstarEnabled},
            {"fwac_lstar_hud", &FW::lstarHud},
            {"fwac_dependent_search", &FW::dependentSearch},
            {"fwac_suggest", &FW::suggestEnabled},
            {"fwac_turbo", &FW::turbo},
            {"fwac_label_releases", &FW::labelReleases},
        };

        constexpr Field<int> kInts[] = {
            {"fwac_algorithm", &FW::algorithm, 0, 1},
            {"fwac_sweep_range", &FW::sweepRange, 1, FWA::MAX_SWEEP},
            // 0 is off. A window can't be wider than the whole search.
            {"fwac_max_window", &FW::maxWindow, 0, 2 * FWA::MAX_SWEEP + 1},
            {"fwac_max_frames", &FW::maxFrames, FWA::MIN_HORIZON, 2400},
            {"fwac_slack", &FW::slack, 0, 20},
            {"fwac_recovery_range", &FW::recoveryRange, 0, 20},
            // Under 50 ms a late ship input could be steered from its own
            // frame, and every late ship window would run to the search limit.
            {"fwac_steer_reaction", &FW::steerReactionMs, 50, 500},
            {"fwac_cbf_readout_threshold", &FW::cbfReadoutThreshold, 0, 20},
            {"fwac_subframe_scan_percent", &FW::subframeScanPercent, 1, 100},
            {"fwac_tight_threshold", &FW::tightThreshold, 0, 20},
            {"fwac_budget_ms", &FW::budgetMs, 1, 100},
            {"fwac_budget_share", &FW::budgetSharePercent, 1, 90},
            {"fwac_max_budget_ms", &FW::maxBudgetMs, 1, 250},
            {"fwac_step_batch", &FW::stepBatch, 1, 64},
            // formatSubframe() prints at most 4 places whatever this says.
            {"fwac_subframe_decimals", &FW::subframeDecimals, 0, 4},
            {"fwac_turbo_budget_ms", &FW::turboBudgetMs, 1, 2000},
            // 0 is meaningful: labelling with 0 (and no CBF value) removes
            // the label from the input under the playhead.
            {"fwac_label_window", &FW::labelWindow, 0, kBandWindowMax},
            {"fwac_label_test_count", &FW::labelTestCount, 1, 100},
            {"fwac_suggest_below", &FW::suggestBelow, 1, 10},
            {"fwac_suggest_z", &FW::suggestZ, 1, 8},
            {"fwac_time_cap", &FW::timeCapMinutes, 0, 600},
        };

        constexpr Field<int64_t> kInt64s[] = {
            {"fwac_cbf_input_hz", &FW::cbfInputHz, 240, FWA::MAX_CBF_HZ},
        };

        constexpr Field<double> kDoubles[] = {
            {"fwac_lstar_respawn", &FW::lstarRespawn, 0.0, 60.0},
            {"fwac_lstar_target", &FW::lstarTarget, 1.0, 1e9},
            {"fwac_lstar_nerve", &FW::lstarNerve, 0.0, 1.0},
            {"fwac_lstar_fatigue", &FW::lstarFatigue, 0.0, 1.0},
            {"fwac_lstar_cps", &FW::lstarCps, 0.0, 4.0},
        };

        constexpr Field<float> kFloats[] = {
            {"fwac_sound_volume", &FW::soundVolume, 0.f, 1.f},
            {"fwac_marker_radius", &FW::markerRadius, 4.f, 60.f},
            {"fwac_marker_scale", &FW::markerScale, 0.1f, 2.f},
            {"fwac_circle_dot", &FW::circleSkinDotRadius, 1.f, 30.f},
            {"fwac_circle_per_frame", &FW::circleSkinRadiusPerFrame, 0.f, 10.f},
            {"fwac_circle_max", &FW::circleSkinMaxRadius, 1.f, 120.f},
            {"fwac_hud_scale", &FW::hudScale, 0.1f, 2.f},
            {"fwac_lstar_hud_scale", &FW::lstarHudScale, 0.1f, 2.f},
            {"fwac_label_cbf", &FW::labelCbf, 0.f, static_cast<float>(kBandWindowMax)},
            // The plain ring's line (Ring thickness, Calculate > Overlay). Up
            // to 5 (Nigel's D11, 2026-11-22: at 6 or more the ring is nearly
            // a filled disc); a saved value over 5 loads as 5.
            {"fwac_ring_width", &FW::ringWidth, 0.5f, 5.f, true},
        };

        constexpr char const* kTiersKey = "fwac_tiers";

        template <typename T, size_t N>
        Limits<T> find(Field<T> const (&table)[N], T FW::* member) {
            for (auto const& f : table)
                if (f.member == member)
                    return {f.lo, f.hi};
            // Only reachable if the menu asks about a field that is not in a
            // table, which is a programming error; the field's own type range
            // keeps the control usable rather than crashing the menu.
            log::error("[GucciBot] fwstore: no limits for a frame-window field");
            return {T{}, T{}};
        }

        // ---- bands ----------------------------------------------------------

        // GucciBot (2026-10-23): a band edge can be a decimal now. It keeps
        // at most the 4 places a marker can print (formatSubframe), so 0.3
        // and a typed 0.30000001 are one edge, and NaN can't get in.
        float bandEdge(float v, float lo) {
            if (!std::isfinite(v))
                v = lo;
            v = std::clamp(v, lo, static_cast<float>(kBandWindowMax));
            return std::round(v * 10000.f) / 10000.f;
        }

        // A whole edge is written as an integer, as it always was, so bands
        // without decimals save exactly as before and an older build reads
        // them unchanged; a decimal edge is written as a number.
        matjson::Value edgeJson(float v) {
            double const d = std::round(static_cast<double>(v) * 10000.0) / 10000.0;
            if (d == std::floor(d))
                return matjson::Value(static_cast<int64_t>(d));
            return matjson::Value(d);
        }

        // The bands as one JSON array in a string, in the format the pre-bz
        // build wrote, so saved bands load unchanged.
        std::string dumpTiers(std::vector<FrameWindowTier> const& tiers) {
            auto arr = matjson::Value::array();
            for (auto const& t : tiers) {
                auto o = matjson::Value::object();
                o["id"] = t.id;
                o["min"] = edgeJson(t.minWindow);
                o["max"] = edgeJson(t.maxWindow);
                o["text"] = t.text;
                o["audio"] = t.audioPath;
                o["hud"] = t.showInHud;
                o["shape"] = static_cast<int>(t.style.shape);
                o["fill"] = static_cast<int>(t.style.fill);
                o["sides"] = t.style.polygonSides;
                o["corner"] = t.style.polygonCornerRadius;
                o["noborder"] = t.style.noBorder;
                o["stroke"] = t.style.strokeSize;
                o["sizescale"] = t.style.sizeScale;
                o["r"] = t.color[0];
                o["g"] = t.color[1];
                o["b"] = t.color[2];
                o["a"] = t.color[3];
                o["image"] = t.imagePath;
                o["pulsemarker"] = t.pulseMarker;
                o["pulsetext"] = t.pulseText;
                o["pulsescale"] = t.pulseScale;
                o["pulsein"] = t.pulseIn;
                o["pulsehold"] = t.pulseHold;
                o["pulseout"] = t.pulseOut;
                // GucciBot (2026-11-16): written only once it's set, so a band
                // without it saves exactly as before.
                if (t.pulseTint || t.pulseColor != FrameWindowTier{}.pulseColor) {
                    o["pulsetint"] = t.pulseTint;
                    o["pulser"] = t.pulseColor[0];
                    o["pulseg"] = t.pulseColor[1];
                    o["pulseb"] = t.pulseColor[2];
                }
                // Saved without the spaces around it (the menu keeps them
                // while typing, the legend ignores them).
                auto const a = t.group.find_first_not_of(" 	");
                if (a != std::string::npos)
                    o["group"] = t.group.substr(a, t.group.find_last_not_of(" 	") - a + 1);
                arr.push(o);
            }
            return arr.dump();
        }

        int64_t jint(matjson::Value const& v, char const* k, int64_t def) {
            auto r = v[k].as<int64_t>();
            return r.isOk() ? r.unwrap() : def;
        }
        double jreal(matjson::Value const& v, char const* k, double def) {
            auto r = v[k].as<double>();
            return r.isOk() ? r.unwrap() : def;
        }
        bool jbool(matjson::Value const& v, char const* k, bool def) {
            auto r = v[k].as<bool>();
            return r.isOk() ? r.unwrap() : def;
        }
        std::string jstr(matjson::Value const& v, char const* k, std::string def) {
            auto r = v[k].asString();
            return r.isOk() ? r.unwrap() : def;
        }

        // Keeps a band inside what the analyzer and the marker drawing cope
        // with. Shared by load and save, so a typed-in value can't be saved
        // out of range either.
        void clampTier(FrameWindowTier& t) {
            t.minWindow = bandEdge(t.minWindow, 0.f);
            t.maxWindow = bandEdge(t.maxWindow, t.minWindow);
            for (auto& c : t.color)
                c = std::clamp(c, 0.f, 1.f);
            for (auto& c : t.pulseColor)
                c = std::isfinite(c) ? std::clamp(c, 0.f, 1.f) : 1.f;
            // A group is a short name. (Not trimmed here: this runs after
            // every keystroke in the menu, and would eat the space typed
            // between two words.) Cut where a character starts, so a name
            // with an accent or an emoji at the cut stays UTF-8 (loadTiers
            // would empty it otherwise).
            utf8::cut(t.group, 40);
            // A label is short too (fwio::kMaxBandLabel says why), cut the
            // same way.
            utf8::cut(t.text, fwio::kMaxBandLabel);
            int const shape = std::clamp(static_cast<int>(t.style.shape), 0, 3);
            int const fill = std::clamp(static_cast<int>(t.style.fill), 0, 2);
            t.style.shape = static_cast<gbshape::Shape>(shape);
            t.style.fill = static_cast<gbshape::Fill>(fill);
            t.style.polygonSides = std::clamp(t.style.polygonSides, 3, 12);
            t.style.polygonCornerRadius = std::clamp(t.style.polygonCornerRadius, 0.f, 1.f);
            t.style.strokeSize = std::clamp(t.style.strokeSize, 0.f, 10.f);
            t.style.sizeScale = std::clamp(t.style.sizeScale, 0.1f, 4.f);
            t.pulseScale = std::clamp(t.pulseScale, 1.f, 3.f);
            t.pulseIn = std::clamp(t.pulseIn, 0.f, 2.f);
            t.pulseHold = std::clamp(t.pulseHold, 0.f, 3.f);
            t.pulseOut = std::clamp(t.pulseOut, 0.f, 3.f);
        }

        // The HUD keys its count labels by band id, so two bands sharing one
        // would share a count. Renumber any repeat.
        void uniqueIds(std::vector<FrameWindowTier>& tiers) {
            std::set<int> seen;
            int next = 1;
            for (auto const& t : tiers)
                next = std::max(next, t.id + 1);
            for (auto& t : tiers) {
                if (t.id < 1 || !seen.insert(t.id).second) {
                    t.id = next++;
                    seen.insert(t.id);
                }
            }
        }

        // The bands with each sound and picture named as a settings text
        // names them (bandpath::sharedName): a bell an older build saved as a
        // full path into the save folder's fw_assets goes by its own name
        // (fw_1.wav), which an import keeps. exportText writes the bands so,
        // and planImport compares them so.
        std::vector<FrameWindowTier> sharedNames(std::vector<FrameWindowTier> tiers) {
            for (auto& t : tiers) {
                t.audioPath = bandpath::sharedName(t.audioPath);
                t.imagePath = bandpath::sharedName(t.imagePath);
            }
            return tiers;
        }

        // Where loadTiers' bands come from. Saved: saved.json (and
        // gucci_test_set), the player's own bands as the menu saved them.
        // Text: a settings text (planImport: Paste settings, Import from
        // file), which can be anyone's.
        enum class From { Saved, Text };

        // A settings text's bands are fwio::kMaxBands at most, and a band's
        // sound or picture from one is kept only when it's a file in the
        // mod's own folders, named as the mod names one (in bands/, or a
        // bell, fw_default.mp3 or a window's clip), of the kind it's for
        // (fwio::bandFile; a bell an older build saved as a full path into
        // fw_assets comes in as its own name, fw_1.wav). saved.json's have
        // no limit, so bands made in the menu before there was one stay, and
        // keep any path the band editor took (the mod still never opens a
        // network one, a file of the wrong kind or one over 32 MB:
        // bandpath::networkOrDevice, ofKind and openable, where each file is
        // opened).
        bool loadTiers(std::string const& text, std::vector<FrameWindowTier>& out, From from = From::Saved) {
            // Checked first (fwio::bandList, through json_parse.hpp): the
            // bands of a pasted settings text can come as a string of JSON
            // (planImport), a player's text.
            auto const list =
                fwio::bandList(text, from == From::Text ? fwio::kMaxBands : static_cast<std::size_t>(-1));
            if (!list)
                return false;
            // A sound's or a picture's file name: empty unless it's UTF-8
            // (fwio::bandText: it becomes a file path), and from a settings
            // text named as a text names it, then empty unless it's a file in
            // the mod's own folders, named as the mod names one, of the kind
            // it's for (fwio::bandFile: an ogg, mp3 or wav for the sound, a
            // png or jpg for the picture).
            auto const fileName = [from](std::string s, bandpath::Kind kind) {
                return from == From::Text ? fwio::bandFile(std::move(s), kind) : fwio::bandText(std::move(s));
            };
            auto const& root = *list;

            FrameWindowTier const def;
            std::vector<FrameWindowTier> tiers;
            tiers.reserve(root.size());
            for (size_t i = 0; i < root.size(); i++) {
                auto const& j = root[i];
                if (!j.isObject())
                    continue;
                FrameWindowTier t;
                t.id = static_cast<int>(jint(j, "id", static_cast<int64_t>(i) + 1));
                // Saves from before 2026-10-23 hold whole numbers; read as
                // numbers, those and decimal edges both come back.
                t.minWindow = static_cast<float>(jreal(j, "min", def.minWindow));
                t.maxWindow = static_cast<float>(jreal(j, "max", def.maxWindow));
                // Each string empty unless it's UTF-8 (fwio::bandText); the
                // sound and the picture by fileName's rule.
                t.text = fwio::bandText(jstr(j, "text", ""));
                t.audioPath = fileName(jstr(j, "audio", ""), bandpath::Kind::Sound);
                t.showInHud = jbool(j, "hud", true);
                t.style.shape = static_cast<gbshape::Shape>(jint(j, "shape", static_cast<int>(def.style.shape)));
                t.style.fill = static_cast<gbshape::Fill>(jint(j, "fill", static_cast<int>(def.style.fill)));
                t.style.polygonSides = static_cast<int>(jint(j, "sides", def.style.polygonSides));
                t.style.polygonCornerRadius = static_cast<float>(jreal(j, "corner", def.style.polygonCornerRadius));
                t.style.noBorder = jbool(j, "noborder", def.style.noBorder);
                t.style.strokeSize = static_cast<float>(jreal(j, "stroke", def.style.strokeSize));
                t.style.sizeScale = static_cast<float>(jreal(j, "sizescale", def.style.sizeScale));
                t.color[0] = static_cast<float>(jreal(j, "r", 1.0));
                t.color[1] = static_cast<float>(jreal(j, "g", 1.0));
                t.color[2] = static_cast<float>(jreal(j, "b", 1.0));
                t.color[3] = static_cast<float>(jreal(j, "a", 1.0));
                t.imagePath = fileName(jstr(j, "image", ""), bandpath::Kind::Picture);
                t.pulseMarker = jbool(j, "pulsemarker", def.pulseMarker);
                t.pulseText = jbool(j, "pulsetext", def.pulseText);
                t.pulseScale = static_cast<float>(jreal(j, "pulsescale", def.pulseScale));
                t.pulseIn = static_cast<float>(jreal(j, "pulsein", def.pulseIn));
                t.pulseHold = static_cast<float>(jreal(j, "pulsehold", def.pulseHold));
                t.pulseOut = static_cast<float>(jreal(j, "pulseout", def.pulseOut));
                t.pulseTint = jbool(j, "pulsetint", def.pulseTint);
                t.pulseColor[0] = static_cast<float>(jreal(j, "pulser", def.pulseColor[0]));
                t.pulseColor[1] = static_cast<float>(jreal(j, "pulseg", def.pulseColor[1]));
                t.pulseColor[2] = static_cast<float>(jreal(j, "pulseb", def.pulseColor[2]));
                t.group = fwio::bandText(jstr(j, "group", ""));
                clampTier(t);
                tiers.push_back(std::move(t));
            }
            if (tiers.empty())
                return false;
            uniqueIds(tiers);
            out = std::move(tiers);
            return true;
        }

        void clampAll(FW& fw) {
            for (auto const& f : kInts)
                fw.*f.member = std::clamp(fw.*f.member, f.lo, f.hi);
            for (auto const& f : kInt64s)
                fw.*f.member = std::clamp(fw.*f.member, f.lo, f.hi);
            for (auto const& f : kDoubles)
                fw.*f.member = std::clamp(fw.*f.member, f.lo, f.hi);
            for (auto const& f : kFloats)
                fw.*f.member = std::clamp(fw.*f.member, f.lo, f.hi);
            for (auto& t : fw.tiers)
                clampTier(t);
            uniqueIds(fw.tiers);
        }

    } // namespace

    Limits<int> limits(int FW::* member) { return find(kInts, member); }
    Limits<int64_t> limits(int64_t FW::* member) { return find(kInt64s, member); }
    Limits<float> limits(float FW::* member) { return find(kFloats, member); }
    Limits<double> limits(double FW::* member) { return find(kDoubles, member); }

    void load() {
        auto* mod = Mod::get();
        auto& fw = SLSettings::get()->frameWindow;

        for (auto const& f : kFlags)
            fw.*f.member = mod->getSavedValue<bool>(f.key, fw.*f.member);
        for (auto const& f : kInts)
            fw.*f.member = static_cast<int>(
                std::clamp<int64_t>(mod->getSavedValue<int64_t>(f.key, fw.*f.member), f.lo, f.hi));
        for (auto const& f : kInt64s)
            fw.*f.member = std::clamp(mod->getSavedValue<int64_t>(f.key, fw.*f.member), f.lo, f.hi);
        for (auto const& f : kDoubles)
            fw.*f.member = std::clamp(mod->getSavedValue<double>(f.key, fw.*f.member), f.lo, f.hi);
        for (auto const& f : kFloats) {
            // getSavedValue with a default also puts the default into the
            // save, so a sparse key is only read once it's there.
            if (f.sparse && !mod->hasSavedValue(f.key))
                continue;
            fw.*f.member = static_cast<float>(std::clamp(
                mod->getSavedValue<double>(f.key, static_cast<double>(fw.*f.member)),
                static_cast<double>(f.lo), static_cast<double>(f.hi)));
        }

        if (mod->hasSavedValue(kTiersKey)) {
            auto const text = mod->getSavedValue<std::string>(kTiersKey, "");
            if (!loadTiers(text, fw.tiers))
                log::warn("[GucciBot] fwstore: saved bands could not be read, using the defaults");
        }
    }

    // ---- the total difficulty's windows ---------------------------------

    namespace {

        // What a window's width comes from.
        constexpr bool FW::* kCountFlags[] = {
            &FW::subframeProbe,      &FW::cbfTickGround,      &FW::twoPlayerFixes,  &FW::shipSteering,
            &FW::testDashReleases,   &FW::testShipReleases,   &FW::testAllReleases, &FW::orbAwareReleaseSkip,
            &FW::checkPastNextInput, &FW::dependentSearch,    &FW::jointSetupSweep, &FW::setupAcrossReleases,
            &FW::entrySweep,         &FW::suggestEnabled};
        constexpr int FW::* kCountInts[] = {
            &FW::algorithm,           &FW::sweepRange,      &FW::maxWindow,    &FW::maxFrames,
            &FW::cbfReadoutThreshold, &FW::steerReactionMs, &FW::suggestBelow, &FW::suggestZ};

        // The settings with what the total needs. More than that stays.
        FW enough(FW s, double tps) {
            FW const usual;
            double const part = tps > 0.0 ? tps / 240.0 : 1.0;
            auto const least = [&](int FW::* m, double v, int top) {
                s.*m = std::max(s.*m, std::min(static_cast<int>(std::ceil(v)), top));
            };
            for (auto const m : kCountFlags)
                s.*m = usual.*m;
            s.algorithm = usual.algorithm;
            s.steerReactionMs = usual.steerReactionMs;
            least(&FW::sweepRange, usual.sweepRange * part, FWA::MAX_SWEEP);
            least(&FW::maxFrames, usual.maxFrames * part, limits(&FW::maxFrames).hi);
            for (auto const m : {&FW::cbfReadoutThreshold, &FW::suggestBelow, &FW::suggestZ})
                least(m, usual.*m, limits(m).hi);
            if (s.maxWindow <= 2 * s.sweepRange)
                s.maxWindow = 0;
            return s;
        }

        struct Held {
            FW own, now;
        };
        std::optional<Held> g_held;

        // What was changed in the menu meanwhile stays changed.
        void ownAgain(FW& s) {
            for (auto const m : kCountFlags)
                if (s.*m == g_held->now.*m)
                    s.*m = g_held->own.*m;
            for (auto const m : kCountInts)
                if (s.*m == g_held->now.*m)
                    s.*m = g_held->own.*m;
        }

    } // namespace

    bool enoughForTotal(double tps) {
        auto const& now = SLSettings::get()->frameWindow;
        auto const need = enough(now, tps);
        return std::ranges::all_of(kCountFlags, [&](auto m) { return now.*m == need.*m; }) &&
               std::ranges::all_of(kCountInts, [&](auto m) { return now.*m == need.*m; });
    }

    void holdForTotal(double tps) {
        putBack();
        auto& fw = SLSettings::get()->frameWindow;
        g_held = Held{fw, enough(fw, tps)};
        for (auto const m : kCountFlags)
            fw.*m = g_held->now.*m;
        for (auto const m : kCountInts)
            fw.*m = g_held->now.*m;
    }

    void putBack() {
        if (!g_held)
            return;
        ownAgain(SLSettings::get()->frameWindow);
        g_held.reset();
    }

    void save() {
        auto* mod = Mod::get();
        clampAll(SLSettings::get()->frameWindow);
        FW fw = SLSettings::get()->frameWindow;
        if (g_held)
            ownAgain(fw);

        for (auto const& f : kFlags)
            mod->setSavedValue<bool>(f.key, fw.*f.member);
        for (auto const& f : kInts)
            mod->setSavedValue<int64_t>(f.key, fw.*f.member);
        for (auto const& f : kInt64s)
            mod->setSavedValue<int64_t>(f.key, fw.*f.member);
        for (auto const& f : kDoubles)
            mod->setSavedValue<double>(f.key, fw.*f.member);
        FW const defaults;
        for (auto const& f : kFloats) {
            if (f.sparse && fw.*f.member == defaults.*f.member && !mod->hasSavedValue(f.key))
                continue;
            mod->setSavedValue<double>(f.key, fw.*f.member);
        }
        mod->setSavedValue<std::string>(kTiersKey, dumpTiers(fw.tiers));
    }

    void resetAll() {
        g_held.reset();  // nothing of the player's own is left to put back
        SLSettings::get()->frameWindow = FrameWindowSettings{};
        // The L* number on screen was solved with the old inputs.
        lstar::Solver::get()->markDirty();
        save();
    }

    namespace {

        // The presets, in kPresetNames' order. A recovery window only counts
        // with Recovery Range.
        struct PresetDef {
            FWA::Algorithm algorithm;
            int recoveryRange;
            bool checkPastNextInput;
        };
        constexpr PresetDef kPresets[kPresetCount] = {
            {FWA::Algorithm::TimeBased, 0, false},
            {FWA::Algorithm::RecoveryRange, 2, false},
            {FWA::Algorithm::RecoveryRange, 2, true},
        };

    } // namespace

    void applyPreset(int preset) {
        if (preset < 0 || preset >= kPresetCount)
            return;
        auto const& p = kPresets[preset];
        auto& fw = SLSettings::get()->frameWindow;
        fw.algorithm = static_cast<int>(p.algorithm);
        if (p.algorithm == FWA::Algorithm::RecoveryRange)
            fw.recoveryRange = p.recoveryRange;
        fw.checkPastNextInput = p.checkPastNextInput;
        save();
    }

    int matchingPreset() {
        auto const& fw = SLSettings::get()->frameWindow;
        for (int i = 0; i < kPresetCount; i++) {
            auto const& p = kPresets[i];
            if (fw.algorithm != static_cast<int>(p.algorithm) || fw.checkPastNextInput != p.checkPastNextInput)
                continue;
            if (p.algorithm == FWA::Algorithm::RecoveryRange && fw.recoveryRange != p.recoveryRange)
                continue;
            return i;
        }
        return -1;
    }

    void resetBands() {
        SLSettings::get()->frameWindow.tiers = FrameWindowSettings{}.tiers;
        save();
    }

    // gucci_test_set: one field by its key, through the same tables load()
    // and save() walk, so a test can't set a field to what load() wouldn't
    // accept. Only the key's own saved value is written.
    std::string setOne(std::string const& key, matjson::Value const& value) {
        auto* mod = Mod::get();
        auto& fw = SLSettings::get()->frameWindow;
        auto number = [&](double lo, double hi, double& out) -> std::string {
            if (!value.isNumber())
                return key + " is a number";
            out = value.asDouble().unwrapOr(0.0);
            if (out < lo || out > hi)
                return fmt::format("{} is {} to {}", key, lo, hi);
            return "";
        };
        for (auto const& f : kFlags) {
            if (key != f.key)
                continue;
            if (!value.isBool())
                return key + " is true or false";
            fw.*f.member = value.asBool().unwrapOr(false);
            mod->setSavedValue<bool>(f.key, fw.*f.member);
            return "";
        }
        double d = 0.0;
        for (auto const& f : kInts) {
            if (key != f.key)
                continue;
            if (auto err = number(f.lo, f.hi, d); !err.empty())
                return err;
            if (d != std::floor(d))
                return key + " is a whole number";
            fw.*f.member = static_cast<int>(d);
            mod->setSavedValue<int64_t>(f.key, fw.*f.member);
            return "";
        }
        for (auto const& f : kInt64s) {
            if (key != f.key)
                continue;
            if (auto err = number(static_cast<double>(f.lo), static_cast<double>(f.hi), d); !err.empty())
                return err;
            if (d != std::floor(d))
                return key + " is a whole number";
            fw.*f.member = static_cast<int64_t>(d);
            mod->setSavedValue<int64_t>(f.key, fw.*f.member);
            return "";
        }
        for (auto const& f : kDoubles) {
            if (key != f.key)
                continue;
            if (auto err = number(f.lo, f.hi, d); !err.empty())
                return err;
            fw.*f.member = d;
            mod->setSavedValue<double>(f.key, fw.*f.member);
            return "";
        }
        for (auto const& f : kFloats) {
            if (key != f.key)
                continue;
            if (auto err = number(f.lo, f.hi, d); !err.empty())
                return err;
            fw.*f.member = static_cast<float>(d);
            mod->setSavedValue<double>(f.key, fw.*f.member);
            return "";
        }
        if (key == kTiersKey) {
            if (!value.isString())
                return key + " is the bands' JSON text, as saved.json holds it";
            std::vector<FrameWindowTier> tiers;
            if (!loadTiers(value.asString().unwrapOr(""), tiers))
                return key + ": those bands could not be read";
            for (auto& t : tiers)
                clampTier(t);
            fw.tiers = std::move(tiers);
            mod->setSavedValue<std::string>(kTiersKey, dumpTiers(fw.tiers));
            return "";
        }
        return key + " is not a Calculate setting";
    }

    matjson::Value getOne(std::string const& key) {
        auto const& fw = SLSettings::get()->frameWindow;
        for (auto const& f : kFlags)
            if (key == f.key)
                return fw.*f.member;
        for (auto const& f : kInts)
            if (key == f.key)
                return static_cast<int64_t>(fw.*f.member);
        for (auto const& f : kInt64s)
            if (key == f.key)
                return fw.*f.member;
        for (auto const& f : kDoubles)
            if (key == f.key)
                return fw.*f.member;
        for (auto const& f : kFloats)
            if (key == f.key)
                return static_cast<double>(fw.*f.member);
        if (key == kTiersKey)
            return dumpTiers(fw.tiers);
        return nullptr;
    }

    // ---- Import and export (see the header)

    namespace {

        // Default Look, on GucciEngine (engine_core.cpp loads it, the
        // Calculate page saves it) under 1.7's keys.
        constexpr char const* kDefaultLookKey = "fw_default_look";
        constexpr char const* kDefaultLookBellsKey = "fw_default_look_bells";

        // A float written short (fwio::shortFloat): 0.08, not
        // 0.07999999821186066. It reads back as the same float.
        matjson::Value floatJson(float f) {
            return matjson::Value(fwio::shortFloat(f));
        }

        // The bands' numbers that aren't whole are floats (dumpTiers writes
        // them as doubles): written short, as floatJson does.
        void shortenBandFloats(matjson::Value& bands) {
            for (auto& band : bands) {
                if (!band.isObject())
                    continue;
                std::vector<std::pair<std::string, float>> floats;
                for (auto const& v : band) {
                    auto const key = v.getKey();
                    if (key && v.isNumber() && v.isExactlyDouble())
                        floats.emplace_back(*key, static_cast<float>(v.asDouble().unwrapOr(0.0)));
                }
                for (auto const& [key, f] : floats)
                    band.set(key, floatJson(f));
            }
        }

        bool isExportKey(std::string_view key) {
            for (auto const& f : kFlags)
                if (key == f.key)
                    return true;
            for (auto const& f : kInts)
                if (key == f.key)
                    return true;
            for (auto const& f : kInt64s)
                if (key == f.key)
                    return true;
            for (auto const& f : kDoubles)
                if (key == f.key)
                    return true;
            for (auto const& f : kFloats)
                if (key == f.key)
                    return true;
            return key == kTiersKey || key == kDefaultLookKey || key == kDefaultLookBellsKey;
        }

    } // namespace

    std::string exportText(int indent, int* count) {
        // A copy, clamped as save() would, so exporting never touches the
        // live settings.
        FW fw = SLSettings::get()->frameWindow;
        clampAll(fw);
        if (g_held)
            ownAgain(fw);  // not what the total's count has them at
        // Advanced's speed and debug settings (fwio::localOnly) stay on this
        // device: not written.
        auto s = matjson::Value::object();
        for (auto const& f : kFlags)
            if (!fwio::localOnly(f.key))
                s[f.key] = fw.*f.member;
        for (auto const& f : kInts)
            if (!fwio::localOnly(f.key))
                s[f.key] = static_cast<int64_t>(fw.*f.member);
        for (auto const& f : kInt64s)
            if (!fwio::localOnly(f.key))
                s[f.key] = fw.*f.member;
        for (auto const& f : kDoubles)
            if (!fwio::localOnly(f.key))
                s[f.key] = fw.*f.member;
        for (auto const& f : kFloats)
            if (!fwio::localOnly(f.key))
                s[f.key] = floatJson(fw.*f.member);
        auto* gb = GucciEngine::get();
        s[kDefaultLookKey] = gb->fwDefaultLook;
        s[kDefaultLookBellsKey] = gb->fwDefaultLookBells;
        // The bands as they're saved (dumpTiers, which loadTiers reads), as
        // a list rather than one string, with their files named as a text
        // names them (sharedNames: a bell saved as a full path into
        // fw_assets is written as fw_1.wav, without the folder and the
        // player's user name in it).
        auto bands = matjson::parse(dumpTiers(sharedNames(fw.tiers))).unwrapOr(matjson::Value::array());
        shortenBandFloats(bands);
        s[kTiersKey] = std::move(bands);
        if (count)
            *count = static_cast<int>(s.size());

        auto root = matjson::Value::object();
        root["kind"] = fwio::kKind;
        root["format"] = fwio::kFormat;
        root["version"] = Mod::get()->getVersion().toVString();
        root["settings"] = std::move(s);
        return root.dump(indent);
    }

    ImportPlan planImport(std::string_view text) {
        ImportPlan p;
        FW const& cur = SLSettings::get()->frameWindow;
        auto* gb = GucciEngine::get();
        p.next = cur;
        p.defaultLook = gb->fwDefaultLook;
        p.defaultLookBells = gb->fwDefaultLookBells;

        auto const opened = fwio::open(text);
        if (opened.error != ImportError::None) {
            p.error = opened.error;
            return p;
        }
        // Advanced's speed and debug settings (fwio::localOnly) stay as this
        // device has them: they aren't read from the text, so they aren't
        // changed or counted, and the note says how many the text had. Read in
        // place, never copied (fwio::countLocalOnly says why).
        auto const& s = opened.settings;
        p.localOnly = fwio::countLocalOnly(s);

        // Counts what reading one setting found; true when it has a value.
        auto took = [&](fwio::Got got) {
            if (got == fwio::Got::Unreadable)
                p.unreadable++;
            else if (got == fwio::Got::Clamped)
                p.clamped++;
            return got == fwio::Got::Read || got == fwio::Got::Clamped;
        };

        double d = 0.0;
        for (auto const& f : kFlags)
            if (!fwio::localOnly(f.key))
                took(fwio::readFlag(s, f.key, p.next.*f.member));
        for (auto const& f : kInts)
            if (!fwio::localOnly(f.key) && took(fwio::readNumber(s, f.key, f.lo, f.hi, true, d)))
                p.next.*f.member = static_cast<int>(d);
        for (auto const& f : kInt64s)
            if (!fwio::localOnly(f.key) &&
                took(fwio::readNumber(s, f.key, static_cast<double>(f.lo), static_cast<double>(f.hi), true, d)))
                p.next.*f.member = static_cast<int64_t>(d);
        for (auto const& f : kDoubles)
            if (!fwio::localOnly(f.key) && took(fwio::readNumber(s, f.key, f.lo, f.hi, false, d)))
                p.next.*f.member = d;
        for (auto const& f : kFloats) {
            if (fwio::localOnly(f.key))
                continue;
            // Against its limits as a float (fwio::readFloat): 0.1 in the
            // text is the 0.1f minimum itself, not under it.
            float v = 0.f;
            if (took(fwio::readFloat(s, f.key, f.lo, f.hi, v)))
                p.next.*f.member = v;
        }
        if (s.contains(kTiersKey)) {
            // A list, as exportText writes it; the string saved.json holds is
            // read too.
            auto const& v = s[kTiersKey];
            // More bands than fwio::kMaxBands bring none (a list is counted
            // before it's written out to be read).
            std::string const bands = v.isArray() && v.size() > fwio::kMaxBands ? std::string()
                                      : v.isArray()                            ? v.dump(matjson::NO_INDENTATION)
                                      : v.isString()                           ? v.asString().unwrapOr("")
                                                                               : std::string();
            std::vector<FrameWindowTier> tiers;
            if (!bands.empty() && loadTiers(bands, tiers, From::Text))
                p.next.tiers = std::move(tiers);
            else
                p.unreadable++;
        }
        took(fwio::readFlag(s, kDefaultLookKey, p.defaultLook));
        took(fwio::readFlag(s, kDefaultLookBellsKey, p.defaultLookBells));
        for (auto const& v : s)
            if (auto const key = v.getKey(); key && !isExportKey(*key))
                p.unknown++;

        clampAll(p.next);

        for (auto const& f : kFlags)
            p.changed += p.next.*f.member != cur.*f.member;
        for (auto const& f : kInts)
            p.changed += p.next.*f.member != cur.*f.member;
        for (auto const& f : kInt64s)
            p.changed += p.next.*f.member != cur.*f.member;
        for (auto const& f : kDoubles)
            p.changed += p.next.*f.member != cur.*f.member;
        for (auto const& f : kFloats)
            p.changed += p.next.*f.member != cur.*f.member;
        // The bands compared with their files named as a text names them
        // (sharedNames), so on a save whose bells are full paths into
        // fw_assets, Copy settings then Paste settings still changes nothing.
        // Bands that are the same that way stay as the player has them.
        if (dumpTiers(sharedNames(p.next.tiers)) != dumpTiers(sharedNames(cur.tiers))) {
            p.changed++;
            p.bandsChanged = true;
        } else {
            p.next.tiers = cur.tiers;
        }
        p.changed += p.defaultLook != gb->fwDefaultLook;
        p.changed += p.defaultLookBells != gb->fwDefaultLookBells;
        return p;
    }

    void applyImport(ImportPlan const& plan) {
        if (plan.error != ImportError::None)
            return;
        SLSettings::get()->frameWindow = plan.next;
        auto* gb = GucciEngine::get();
        gb->fwDefaultLook = plan.defaultLook;
        gb->fwDefaultLookBells = plan.defaultLookBells;
        auto* mod = Mod::get();
        mod->setSavedValue(kDefaultLookKey, plan.defaultLook);
        mod->setSavedValue(kDefaultLookBellsKey, plan.defaultLookBells);
        // The L* number on screen was solved with the old inputs.
        lstar::Solver::get()->markDirty();
        save();
    }

} // namespace gucci::fwstore

$on_mod(Loaded) {
    gucci::fwstore::load();
}
