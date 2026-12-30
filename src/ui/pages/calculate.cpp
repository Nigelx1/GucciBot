// The Calculate page: settings for anticroom's frame-window analyzer
// (src/analysis/ac/), and a Run card for it. Written fresh for the 2026-10
// menu. The grouping, labels and most help texts follow anticroom's own
// Frame Windows tab in the Silicate fork (src/ui/manager.cpp) -- Overlay,
// Sound, Bands, Precision, Measurement, CBF Counting, Releases, Run -- with
// the everyday settings first and the run-speed and debug options under
// Advanced. Credit for those texts goes to anticroom.
//
// Every control writes straight into SLSettings::get()->frameWindow, which the
// analyzer reads live, and the page saves the lot through fwstore::save() at
// the end of any frame where something changed (analysis/ac/fw_settings_store).
// The slider bounds come from the same table save() clamps with.
//
// The Run card calls the same GucciEngine::analyzeFrameWindows() as the Macro
// page's Calculate button, so both start a run the same way (the pause-menu
// dismissal and the conflict log live there, not here).

#include "core/platform.hpp"
#include "ui/band_files.hpp"
#include "ui/pages.hpp"
#include "ui/kit.hpp"
#include "ui/look.hpp"
#include "ui/probe.hpp"
#include "ui/search.hpp"
#include "ui/share.hpp"
#include "ui/ui.hpp"

#include "analysis/ac/framewindow.hpp"
#include "analysis/ac/fw_presets.hpp"
#include "analysis/ac/fw_settings_store.hpp"
#include "analysis/ac/lstar.hpp"
#include "core/GucciBot.hpp"
#include "hacks/legit.hpp"

#include <Geode/Geode.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/general.hpp>
#include <imgui.h>
#include <matjson.hpp>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string>

namespace gucci::ui::pages {

    namespace {

        using FW = FrameWindowSettings;

        FW& S() { return SLSettings::get()->frameWindow; }
        FrameWindowAnalyzer& analyzer() { return ::Bot::get()->frameWindow(); }

        // What changed this frame. Settings are saved once at the end of the
        // page; a change to how windows look also rebuilds the HUD (otherwise
        // it keeps its old bands until the next attempt) and draws the
        // markers of the last few seconds again in the new look
        // (FrameWindowAnalyzer::redrawPassed), and a change to an L* input
        // makes the solved number stale.
        bool g_changed = false;
        bool g_look = false;
        bool g_lstar = false;

        // Page state, not settings.
        bool g_showAdvanced = false;
        bool g_askClear = false;
        bool g_askReset = false;
        std::set<int> g_openBands;

        constexpr const char* kClearId = "##fw-clear";
        constexpr const char* kResetId = "##fw-reset";

        // GucciBot (2026-12-22): the settings that decide a count are grayed out
        // while Calculate runs (Measurement, Sub-tick (CBF) counting, Advanced's
        // Experimental and Reset). It reads many of them as it goes, so one
        // changed in the middle counted the clicks before it one way and the ones
        // after it another. Run speed, looks and sounds stay free.
        constexpr const char* kRunWaits = "These wait for the run to finish.";

        // GucciBot (2026-11-29, Nigel's call on Denis's report): with Default
        // Look on, the markers and the corner count show NaN GD's colors and
        // legend, not the bands, so editing a band seemed to do nothing. The
        // first band change while it's on (an edit, an added, removed or moved
        // band, a sort or a reset) offers to turn it off. One press does it;
        // nothing changes without the press, and whatever the answer it isn't
        // offered again until the game restarts.
        constexpr const char* kLookOfferId = "##fw-look-offer";
        bool g_lookOfferWanted = false;  // a band changed while Default Look was on
        bool g_lookOffered = false;      // offered this session

        // ---- rows bound to a setting

        bool flag(const char* label, const char* hint, bool FW::* m, bool look = false) {
            if (!kit::SwitchRow(label, hint, &(S().*m)))
                return false;
            g_changed = true;
            g_look |= look;
            return true;
        }

        bool feature(const char* label, const char* hint, bool FW::* m, bool look = false) {
            bool flipped = false;
            bool const open = kit::FeatureBegin(label, hint, &(S().*m), nullptr, &flipped);
            if (flipped) {
                g_changed = true;
                g_look |= look;
            }
            return open;
        }

        bool slider(const char* label, const char* hint, int FW::* m, const char* fmt = "%d", bool look = false) {
            auto const lim = fwstore::limits(m);
            if (!kit::SliderRow(label, hint, &(S().*m), lim.lo, lim.hi, fmt))
                return false;
            g_changed = true;
            g_look |= look;
            return true;
        }

        bool slider(const char* label, const char* hint, float FW::* m, const char* fmt = "%.2f", bool look = false) {
            auto const lim = fwstore::limits(m);
            if (!kit::SliderRow(label, hint, &(S().*m), lim.lo, lim.hi, fmt))
                return false;
            g_changed = true;
            g_look |= look;
            return true;
        }

        bool number(const char* label, const char* hint, double FW::* m, double step, const char* fmt) {
            kit::RowBegin(label, hint);
            bool const changed = kit::InputDouble(label, &(S().*m), step, fmt);
            kit::RowEnd();
            if (changed)
                g_changed = true;
            return changed;
        }

        // GucciBot (2026-12-22): whether a window of this many whole frames is in
        // a band that's shown, looked up as L*, Copy info and the markers do.
        bool inShownBand(int frames) {
            auto const* band = analyzer().tierForValue(frames, frames);
            return band && band->showInHud;
        }

        // GucciBot (2026-12-22): Max window stops a count at N frames and keeps it
        // as exactly N, so when a shown band goes past N, easy clicks land in the
        // bands and L* as N-frame ones. The Speed preset sets it past the bands;
        // this is for one set by hand, or bands changed since. It says what to set,
        // under the slider and on the Bands card. A click's room can all be on one
        // side, so the Search distance has to reach that far too.
        void maxWindowNote() {
            auto const& s = S();
            if (s.maxWindow == 0)
                return;
            int const widest = 2 * s.sweepRange + 1;  // the most a count can come to
            int const past = fwpresets::pastBands(s.maxWindow, widest, inShownBand);
            if (past <= s.maxWindow)
                return;
            bool const noEnd = past > widest;
            std::string fix = noEnd ? std::string("Turn Max window off")
                                    : fmt::format("Set Max window to {} or more, or off", past);
            int const search = noEnd ? fwpresets::kDefaultSearch : std::min(past - 1, fwpresets::kDefaultSearch);
            if (s.sweepRange < search)
                fix += fmt::format(", and raise Search distance to {} or more", search);
            std::string const stop = fmt::format("{} frame{}", s.maxWindow, s.maxWindow == 1 ? "" : "s");
            kit::Note(fmt::format("Max window stops counting at {}, but your bands go {}. A click that reaches it counts "
                                  "as exactly {} in your bands and in L*, however easy it is. {}.",
                                  stop, noEnd ? std::string("on past that") : fmt::format("to {}", past - 1), stop, fix)
                          .c_str(),
                      Tone::Warn);
        }

        // ---- L*

        // The in-level L* readout solves for itself whenever the solver is
        // marked dirty, and records each input's frame while it does so it
        // can count them off as the player passes them. A solve started from
        // here would skip that bookkeeping, so when the readout is going to
        // run, the button just marks the solver dirty and lets it. The
        // readout only runs while a macro plays (framewindow.cpp render's
        // `want`, since build -dv): in a level with the macro idle or
        // recording, the button solves by itself.
        bool readoutWillSolve() {
            auto const& s = S();
            auto const& fw = analyzer();
            return s.enabled && s.lstarEnabled && s.lstarHud && PlayLayer::get() &&
                   GucciEngine::get()->isPlaying() && !fw.results().empty() && !fw.running() &&
                   !fw.returning();
        }

        void solveLStar() {
            auto* solver = lstar::Solver::get();
            if (readoutWillSolve()) {
                solver->markDirty();
                return;
            }
            auto const& s = S();
            auto& fw = analyzer();
            lstar::Settings ls;
            ls.m_tps = fw.resultsTps();
            ls.m_respawnSeconds = s.lstarRespawn;
            ls.m_targetSeconds = s.lstarTarget > 0.0 ? s.lstarTarget : 86400.0;
            ls.m_nerve = s.lstarNerve;
            ls.m_fatigue = s.lstarFatigue;
            ls.m_cps = s.lstarCps;
            ls.m_useNerve = s.lstarUseNerve;
            ls.m_useFatigue = s.lstarUseFatigue;
            ls.m_useCps = s.lstarUseCps;
            solver->start(fw.precisionInputs(), ls);
        }

        // ---- cards

        // The run and its results: the Calculate card's rows, and (compact)
        // Compact Mode's Calculate tab's. That window is narrow: its buttons
        // fill the line, what's only for afterwards (Copy info, Clear, Share
        // my windows) stays on the page, and so do the long hints.
        void runRows(bool compact) {
            auto* gb = GucciEngine::get();
            auto& fw = analyzer();
            auto const& actions = gb->replay.m_actionAtom.m_actions;
            float const width = compact ? -1.f : 0.f;

            if (fw.running()) {
                // What it's doing is in the corner box over the level too
                // (ui/shell.cpp drawOverlay), with the room for it.
                std::string const done = fmt::format("{:.0f}%", fw.progress() * 100.f);
                kit::Progress(fw.progress(), compact ? done.c_str() : fw.statusLine().c_str());
                kit::Gap(0.25f);
                if (kit::Button("Cancel", Tone::Bad, width))
                    gb->cancelAnalysis();
            } else if (fw.returning()) {
                std::string const back = fmt::format("Back to frame {}", fw.returnFrame());
                kit::Progress(fw.returnProgress(), back.c_str());
                kit::Gap(0.25f);
                if (kit::Button("Stop", Tone::Plain, width))
                    fw.stopReturn();
            } else {
                bool const canRun = PlayLayer::get() && !actions.empty();
                ImGui::BeginDisabled(!canRun || legit::on());  // a Calculate run is a cheat
                if (kit::Button("Calculate", Tone::Accent, width))
                    gb->analyzeFrameWindows();
                ImGui::EndDisabled();
                if (!compact && !fw.results().empty()) {
                    ImGui::SameLine();
                    if (kit::Button("Copy info")) {
                        bool const ok = geode::utils::clipboard::write(fw.describe());
                        gb->fwAcReport = ok ? "Copied the window info." : "Couldn't write to the clipboard.";
                        gb->fwAcOk = ok;
                    }
                    ImGui::SameLine();
                    if (kit::Button("Clear", Tone::Bad))
                        g_askClear = true;
                }
                // GucciBot (2026-11-15): Share my windows (ui/share.hpp), Nigel's ask of 11-11. On the
                // row's next line when it wouldn't fit beside the others (a phone's narrow menu).
                if (!compact) {
                    ImGui::SameLine();
                    if (ImGui::GetContentRegionAvail().x <
                        ImGui::CalcTextSize("Share my windows").x + ImGui::GetStyle().FramePadding.x * 4.f)
                        ImGui::NewLine();
                    share::button();
                }
                if (!canRun)
                    kit::Hint("Needs a level open and a macro loaded.");
                else if (legit::on())
                    kit::Hint(legit::kReason);
                else if (!compact && !fw.results().empty())
                    kit::Hint("Copy info: the precision and window breakdown in the format NaN uses in video "
                              "descriptions, grouped by your bands.");
                if (!compact)
                    share::notes();
                // GucciBot (2026-11-15): a user's ask, after a 7-hour run stopped at about 85% and was
                // saved with its windows. Only when some clicks have a window and some don't
                // (FrameWindowAnalyzer::resumePoint); it counts every input without one and keeps the rest.
                if (canRun) {
                    if (auto const rp = fw.resumePoint(PlayLayer::get()); rp.valid) {
                        kit::Gap(0.25f);
                        ImGui::BeginDisabled(legit::on());
                        if (kit::Button(compact ? "Continue" : "Continue from where it stopped", Tone::Plain, width))
                            gb->analyzeFrameWindows(true);
                        ImGui::EndDisabled();
                        // GucciBot (2026-12-22): the page's two lines below in short, the settings part too:
                        // Sub-tick (CBF) is a few rows under Continue in that window, and only the TPS is
                        // checked against the first part (startRun).
                        if (compact)
                            kit::Hint(fmt::format("{} of {} clicks are counted. Keep the same settings.", rp.counted,
                                                  rp.counted + rp.left)
                                          .c_str());
                        // GucciBot (2026-11-15): after a run that stopped while counting again
                        // windows from an older one, those past the stop are counted again too.
                        else if (rp.recount)
                            kit::Hint(fmt::format("{} of {} clicks are counted. The last run stopped while counting "
                                                  "again windows from an older run, so Continue counts the other {} "
                                                  "from click {}, those windows among them, and keeps the rest. Use "
                                                  "the same settings as that run, or the two parts won't match.",
                                                  rp.counted, rp.counted + rp.left, rp.left, rp.number)
                                          .c_str());
                        else
                            kit::Hint(fmt::format("{} of {} clicks have a window. Continue counts the other {}, "
                                                  "starting at click {}, and keeps every window already counted. "
                                                  "Use the same settings as the first run, or the two parts won't "
                                                  "match.",
                                                  rp.counted, rp.counted + rp.left, rp.left, rp.number)
                                          .c_str());
                    }
                }
                // GucciBot (2026-12-27): the middle path, Juice's idea (FrameWindowAnalyzer::startMiddle).
                if (canRun && !compact) {
                    kit::Gap(0.25f);
                    ImGui::BeginDisabled(legit::on());
                    if (kit::Button("Middle path", Tone::Plain)) {
                        // The copy is loaded afterwards, so nothing unsaved may be left behind.
                        if (share::macroAsSaved())
                            gb->findMiddlePath();
                        else
                            warnNotice("Save the macro first: the middle path is a copy beside it.", 6.f);
                    }
                    ImGui::EndDisabled();
                    kit::Hint("Makes a copy of this macro with every click where it has the most room: the middle of "
                              "its window, or a bit off it when that makes the next click easier. The copy is saved "
                              "beside this macro and counted. This macro stays as it is.");
                }
                // Mods that step frames themselves throw the numbers off; this
                // was only written to the log.
                if (auto const& conflicts = gb->analyzerConflicts(); !conflicts.empty())
                    kit::Note(branded(conflicts).c_str(), Tone::Warn);
                // GucciBot (2026-11-10): the "Mute while it runs" switch is gone
                // (Nigel: "ditch the switch"). The analyzer mutes the game for
                // the whole run on its own (muteAudio), so the switch did
                // nothing; an old saved calc_mute is never read.
            }

            if (!fw.results().empty())
                kit::Hint(fmt::format("{} measured, {} skipped, {} desynced", fw.measuredCount(), fw.skippedCount(),
                                      fw.desyncCount())
                              .c_str());
            if (!fw.running() && !gb->fwAcReport.empty())
                kit::Note(gb->fwAcReport.c_str(), gb->fwAcOk ? Tone::Muted : Tone::Warn);
            // GucciBot (2026-11-17): GD 2.2091's own Ignore Damage was on while
            // these were counted (FrameWindowAnalyzer::gdIgnoreDamage; kept in
            // the windows file). Share my windows marks its picture too.
            if (fw.gdIgnoreDamage() && (fw.running() || !fw.results().empty()))
                kit::Note("GD's Ignore Damage was on while some of these windows were counted, so deaths didn't "
                          "count: they aren't legit. It only exists in editor levels. Turn it off in the pause "
                          "menu, then press Calculate again.",
                          Tone::Bad);
            // GucciBot (2026-11-15): windows from 2.0.0-beta.5 or older on a 1-player level, with
            // clicks under the player-2 flag (FrameWindowAnalyzer::olderP2Count).
            if (auto* pl = PlayLayer::get(); pl && !fw.running() && fw.olderP2Count() && !fw.results().empty() &&
                                             !(pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode))
                kit::Note("These windows were counted by an older version (2.0.0-beta.5 or before), which counted "
                          "this macro's ship and wave clicks as cube clicks on this level. Press Calculate to count "
                          "them again from the start.",
                          Tone::Warn);
        }

        void runCard() {
            kit::BeginCard("Calculate", "Measures how far each input of the loaded macro can move and still pass. "
                                         "The whole frame-window trend started with NaN GD.");
            runRows(false);
            kit::EndCard();
        }

        // What a Calculate preset does (fwstore::applyPreset), for its row's hint.
        const char* presetHint(int preset) {
            switch (preset) {
                case 0:
                    return "Balanced, the default: the strict count. A shift counts only if the macro survives it "
                           "(ship steering, under Measurement, aside)";
                case 1:
                    return "Accuracy: Recovery Range at 2. A shift that dies still counts if moving the next input up "
                           "to 2 frames saves it. Slightly slower";
                case 2:
                    return "Absolute: Accuracy, and each test runs on past the next input (Check past next input, "
                           "under Advanced). The most thorough and the slowest; experimental";
                default:
                    return "Custom: the settings below match none of these. They set only the algorithm, the recovery "
                           "window and Check past next input";
            }
        }

        void measurementCard() {
            auto& s = S();
            bool const running = analyzer().running();
            kit::BeginCard("Measurement", "How an input is judged.");
            if (running)
                kit::Hint(kRunWaits);
            ImGui::BeginDisabled(running);

            // GucciBot (2026-10-23): presets, after anticroom's antics-counter (beta.4's Accuracy, beta.7's
            // Absolute; Fast was dropped). Read off the settings every frame, so Custom when none matches.
            // GucciBot (2026-12-22): "Preset" until now; the Presets card above has an Accuracy of its own.
            int preset = fwstore::matchingPreset();
            if (kit::ChoiceRow("Counting rules", presetHint(preset), &preset, fwstore::kPresetNames,
                               fwstore::kPresetCount))
                fwstore::applyPreset(preset);

            const char* algos[] = {"Time-Based", "Recovery Range"};
            // GucciBot (2026-10-23): the hint said "Stricter", from anticroom's old tooltip, but Recovery Range only
            // ever rescues a shift, so it widens windows; the antics-counter beta.4 changelog says as much.
            if (kit::ChoiceRow("Algorithm",
                               "Time-Based counts a shift only if the macro survives it. Recovery Range also counts "
                               "one that dies if moving the next input up to the recovery window either way saves "
                               "it, so it is more lenient, and slower.",
                               &s.algorithm, algos, 2))
                g_changed = true;
            if (s.algorithm == static_cast<int>(FrameWindowAnalyzer::Algorithm::RecoveryRange))
                slider("Recovery window", "How far the next input can be moved while looking for a recovery",
                       &FW::recoveryRange, "%d frames");

            // GucciBot (2026-10-23): "Sweep range" until now. anticroom renamed it in antics-counter beta.6 so it
            // isn't mistaken for Max Window; it is saved under the same key (fwac_sweep_range) as before.
            slider("Search distance",
                   "How many frames on either side of each input to test. Testing stops at the first death, so a "
                   "wide range is still fast on tight inputs",
                   &FW::sweepRange, "%d frames");
            // GucciBot (2026-10-23): Max Window, from anticroom's antics-counter beta.6 changelog.
            slider("Max window",
                   "Stops counting an input once its window reaches this many frames and marks it N+, so a lenient "
                   "input doesn't take a whole search. Off counts every window out to the search distance",
                   &FW::maxWindow, s.maxWindow == 0 ? "off" : "%d frames");
            maxWindowNote();
            // GucciBot (2026-10-23): this said the player "must survive" this long; it only caps each test, as
            // anticroom's own tooltip says.
            slider("Horizon",
                   "The longest a test runs after a shifted input. A test ends Slack frames before the next input, "
                   "so this only cuts it short when that input is far off. 240 is one second at 240 TPS",
                   &FW::maxFrames, "%d ticks");
            slider("Slack",
                   "Ends a test early when the next input is this close, so it isn't judged on frames that belong "
                   "to the next input",
                   &FW::slack, "%d frames");

            flag("Full range sweep",
                 "Keeps testing past the first death. Slower, and survivors past a gap still aren't counted. "
                 "Sub-tick counting doesn't bisect edges while it's on",
                 &FW::fullRangeSweep);
            // GucciBot (2026-10-23): Entry sweep and Dependent pair search both pick their inputs by the Tight
            // threshold whatever else is on (advanceEntryPass, beginDependentPass), and the Sub-tick (CBF) counting
            // card shows that slider only while it counts tight inputs alone. Otherwise the slider shows here,
            // under the two switches, while either is on, and their hints say where it is in each case.
            bool const tightOnCbf = s.subframeProbe && !s.subframeAll;
            char const* const tightWhere =
                tightOnCbf ? ", on the Sub-tick (CBF) counting card" : ", which shows below while this is on";
            std::string const entryHint =
                std::string("Re-tests tight inputs with the previous input placed at each edge of its window and "
                            "reports the span. About 3x the work. Tight means within the Tight threshold") +
                tightWhere;
            flag("Entry sweep", entryHint.c_str(), &FW::entrySweep);
            // GucciBot (2026-10-23): reworked after anticroom's antics-counter beta.6 changelog (framewindow.cpp,
            // above beginDependentPass); the hint says what it does now.
            std::string const dependentHint =
                std::string("Re-measures each tight input with the input just before it moved to the edges of its "
                            "own window, when that input is within the search distance. If that changes its window "
                            "by more than a frame, the marker shows ~N, its average window where it can still be "
                            "hit. Tight means within the Tight threshold") +
                tightWhere;
            flag("Dependent pair search", dependentHint.c_str(), &FW::dependentSearch);
            if (!tightOnCbf && (s.entrySweep || s.dependentSearch))
                slider("Tight threshold",
                       "Entry sweep and Dependent pair search only re-test inputs with a window this tight or "
                       "tighter. The same setting as the Tight threshold on the Sub-tick (CBF) counting card",
                       &FW::tightThreshold, "%d frames");
            if (feature("Suggestions for suspicious clicks",
                        "Calculate's count stays strict (ship steering aside). A tight click right after another "
                        "input is also counted "
                        "Juice's way (his Alignment-Independent method: the input before it moved across its own "
                        "window), and when that comes out wider the Frame Editor flags the click: \"my suggestion is "
                        "x frames\". A tight click that the input after it pins, its own release for one, is "
                        "counted with that one free to move too",
                        &FW::suggestEnabled)) {
                slider("Suspicious at", "A strict window this small or smaller", &FW::suggestBelow,
                       "%d frames or fewer");
                slider("Move the others", "How far either way the inputs around it are moved", &FW::suggestZ,
                       "up to %d frames");
                kit::FeatureEnd();
            }
            if (feature("Joint setup sweep",
                        "Resolves back-to-back clicks together instead of judging each against where the macro "
                        "placed the others. A click is back-to-back when it comes within the Search distance of the "
                        "same player's press right before it, with nothing in between: platformer, where you can "
                        "press while holding another button. Costs extra tests",
                        &FW::jointSetupSweep)) {
                // GucciBot (2026-12-20): groups across releases (detectSetupGroups).
                flag("Across releases",
                     "Also joins a click to the press before it when all that's between them is that player's "
                     "releases Calculate doesn't measure: cube, ball, UFO and spider ones unless All releases is on, "
                     "ship and swing ones with Ship and swing releases off, robot ones after a non-dash orb with "
                     "Orb-aware release skip on (one that ends a dash orb is none of these while Dash orb releases "
                     "is on), and any release on its press's frame. The Search distance then counts from the last of "
                     "those releases, not from the press. Off by default because it changes those modes' counts",
                     &FW::setupAcrossReleases);
                flag("Show setup range", "Reports those inputs as the range their setup can produce, \"Can be from 1 "
                                         "to 4\"",
                     &FW::showSetupRange, true);
                kit::FeatureEnd();
            }
            // GucciBot (2026-11-10): Ship Steering, from Antic's Counter's behavior (beta.17's rule, 2026-11-16).
            if (feature("Ship steering",
                        "A ship click or release that kills you still counts if taps a person could make, starting "
                        "your reaction time after the moved click, get you back to the macro's own inputs by the end "
                        "of the normal test, and you then survive the macro's next click on them, the way you'd save "
                        "it when playing. Closer to how ship is really played, and a little slower. Off counts ship "
                        "like every other mode",
                        &FW::shipSteering)) {
                slider("Reaction time",
                       "How long after the moved click ends (its release) before steering can start. Lower is more "
                       "lenient",
                       &FW::steerReactionMs, "%d ms");
                kit::FeatureEnd();
            }

            kit::Section("Releases");
            // GucciBot (2026-12-22): it counts whatever the three below it say
            // (ac/release_rules.hpp).
            flag("Dash orb releases",
                 "Measure the release that ends a dash orb, in every mode. The switches below are for the other "
                 "releases",
                 &FW::testDashReleases);
            flag("Ship and swing releases", "Measure releases in ship and swing", &FW::testShipReleases);
            flag("All releases",
                 "Also the other cube, ball, UFO and spider releases. Holding still affects physics there, just "
                 "less. Roughly doubles the run time",
                 &FW::testAllReleases);
            flag("Orb-aware release skip",
                 "Skips robot releases when the click before touched a non-dash orb, since those can't be retimed "
                 "separately. Dash orb releases aren't skipped",
                 &FW::orbAwareReleaseSkip);

            ImGui::EndDisabled();
            kit::EndCard();
        }

        void cbfCard() {
            bool const running = analyzer().running();
            kit::BeginCard("Sub-tick (CBF) counting",
                           "Reads windows finer than one frame, the way Click Between Frames splits a tick.");
            if (running)
                kit::Hint(kRunWaits);
            ImGui::BeginDisabled(running);
            if (feature("Count sub-tick windows",
                        "Splits the player update into fractions of a tick and reports fractional frames. TPS is "
                        "not changed",
                        &FW::subframeProbe)) {
                auto& s = S();
                auto const hz = fwstore::limits(&FW::cbfInputHz);
                kit::RowBegin("Input rate",
                              "The polling rate to simulate, in Hz. 24000 gives 100 slots per tick at 240 TPS. "
                              "Raising it barely affects speed");
                ImGui::SetNextItemWidth(kit::Avail());
                int64_t const step = 240;
                if (ImGui::InputScalar("##cbfhz", ImGuiDataType_S64, &s.cbfInputHz, &step, nullptr, "%lld")) {
                    s.cbfInputHz = std::clamp(s.cbfInputHz, hz.lo, hz.hi);
                    g_changed = true;
                }
                kit::RowEnd();

                flag("Count every input", "Instead of only tight ones. Each one takes a full sub-tick pass",
                     &FW::subframeAll);
                // GucciBot (2026-10-23): the hint says Entry sweep and Dependent pair search read it too (a copy of
                // this slider shows under their switches on the Measurement card when this one is hidden).
                if (!s.subframeAll)
                    slider("Tight threshold",
                           "Only inputs with a window this tight or tighter are counted. It also picks which inputs "
                           "Entry sweep and Dependent pair search re-test",
                           &FW::tightThreshold, "%d frames");
                // GucciBot (2026-11-15): Full range sweep turns bisecting off
                // (framewindow.cpp m_bisect), and the stride only acts with
                // it, so it shows only under Bisect edges.
                flag("Bisect edges",
                     "Binary-searches the edges instead of testing every slot. Much faster, but can't see gaps "
                     "inside the window. Not with Full range sweep",
                     &FW::subframeBisect);
                if (s.subframeBisect)
                    slider("Search stride",
                           "Distance between probes before an edge is bisected. Smaller gaps can be missed; 1 tests "
                           "every slot. Not with Full range sweep",
                           &FW::subframeScanPercent, "%d%%");
                // GucciBot (2026-10-23): from anticroom's antics-counter beta.6 changelog ("Small CBF count speed
                // optimization"); the search is ours. Only with bisected edges, so only shown with them.
                if (s.subframeBisect)
                    flag("Faster sub-tick search",
                         "Fewer test runs for each sub-tick input: the search starts at the edges the whole-frame "
                         "count found instead of walking out from the input. Windows come out the same unless one "
                         "has a gap inside it smaller than a frame; this search can step over that gap, so the "
                         "window can come out different, usually wider. Off while the two are being compared. Not "
                         "with Full range sweep",
                         &FW::fastSubtick);
                if (feature("Whole numbers on markers",
                            "Keep the whole-frame count on the markers and show the sub-tick value in the top right "
                            "readout instead",
                            &FW::cbfWholeMarkers, true)) {
                    slider("Readout under", "Only show the readout when the window is this many frames or tighter",
                           &FW::cbfReadoutThreshold, "%d frames", true);
                    kit::FeatureEnd();
                }
                flag("Tick-quantized ground",
                     "Only split a tick if the player was already on the ground going into it, like real CBF. Off "
                     "lets every tick split, which CBF doesn't do",
                     &FW::cbfTickGround);
                kit::FeatureEnd();
            }
            ImGui::EndDisabled();
            kit::EndCard();
        }

        // GucciBot (2026-10-29, Nigel's decision 9): anticroom's text in the
        // level. It was drawn, saved and loaded with the windows, but nothing
        // could write any. A message stands above an input (centered over the
        // inputs it spans), placed with the markers. Messages are results:
        // kept with the macro as a typed window is, and through a run.
        void messagesSection() {
            auto* gb = GucciEngine::get();
            auto& fw = analyzer();
            auto& messages = fw.messages();
            auto const& results = fw.results();

            kit::Section("Text in the level");
            kit::Hint("Words drawn above an input, with the markers, and saved with the macro's windows. <cr>red</c> "
                      "colors part of it: r g b y o p l a d j s c, or a color like <c#ff8800>.");
            if (fw.running()) {
                kit::Hint("Not while Calculate runs.");
                return;
            }
            if (results.empty()) {
                kit::Hint("It stands over measured inputs: Calculate first.");
                return;
            }
            if (!S().showMarkers)
                kit::Note("Shown only while Markers is on.", Tone::Warn);

            int const count = static_cast<int>(results.size());
            // The measured input the playhead has reached, in a level.
            int here = -1;
            if (PlayLayer::get()) {
                uint32_t const now = gb->updater.getFrame();
                for (int k = 0; k < count && results[static_cast<size_t>(k)].frame <= now; k++)
                    here = k;
            }
            // Which row of the Every input table a measured input is.
            auto const inputs = fw.allInputs(true);
            auto const describe = [&](int mark) {
                auto const& mk = results[static_cast<size_t>(mark)];
                int number = 0;
                for (auto const& in : inputs)
                    if (in.mark == mark) {
                        number = in.number;
                        break;
                    }
                std::string const kind = fmt::format("{}{}", mk.player2 ? "P2 " : "", mk.release ? "release" : "press");
                return number > 0 ? fmt::format("Measured input {} of {}: #{} in the table ({}), frame {}", mark + 1,
                                                count, number, kind, mk.frame)
                                  : fmt::format("Measured input {} of {}: {} at frame {}", mark + 1, count, kind,
                                                mk.frame);
            };

            bool edited = false;  // redraw it in the level
            bool save = false;    // and keep it with the macro
            int removeAt = -1;
            for (size_t i = 0; i < messages.size(); i++) {
                auto& m = messages[i];
                ImGui::PushID(static_cast<int>(i));
                kit::Divider();
                kit::RowBegin("Text", "The switch shows or hides it");
                if (kit::Switch("on", &m.enabled))
                    edited = save = true;
                ImGui::SameLine();
                if (kit::InputText("text", &m.text, "Hello <cg>there</c>"))
                    edited = save = true;
                kit::RowEnd();

                m.startIndex = std::clamp(m.startIndex, 0, count - 1);
                int first = m.startIndex + 1;
                kit::RowBegin("Over input", describe(m.startIndex).c_str());
                if (kit::InputInt("first", &first)) {
                    m.startIndex = std::clamp(first, 1, count) - 1;
                    edited = save = true;
                }
                kit::RowEnd();
                int span = std::max(1, m.span);
                kit::RowBegin("Inputs it spans", "It stands centered over them");
                if (kit::InputInt("span", &span)) {
                    m.span = std::clamp(span, 1, count - m.startIndex);
                    edited = save = true;
                }
                kit::RowEnd();
                // Sliders redraw it as they move and save when let go.
                kit::RowBegin("Size", nullptr);
                edited |= kit::SliderFloat("size", &m.scale, 0.1f, 2.f, "%.2fx");
                save |= ImGui::IsItemDeactivatedAfterEdit();
                kit::RowEnd();
                kit::RowBegin("Height", "Above the inputs, in level units");
                edited |= kit::SliderFloat("height", &m.offsetY, -150.f, 300.f, "%.0f");
                save |= ImGui::IsItemDeactivatedAfterEdit();
                kit::RowEnd();

                ImGui::BeginDisabled(here < 0 || here == m.startIndex);
                if (kit::Button("Move to the playhead")) {
                    m.startIndex = here;
                    m.span = std::clamp(m.span, 1, count - here);
                    edited = save = true;
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (kit::Button("Remove", Tone::Bad))
                    removeAt = static_cast<int>(i);
                ImGui::PopID();
            }
            if (removeAt >= 0) {
                messages.erase(messages.begin() + removeAt);
                edited = save = true;
            }

            kit::Gap(0.3f);
            if (kit::Button("Add text", Tone::Accent)) {
                FrameWindowMessage m;
                m.startIndex = std::max(0, here);
                messages.push_back(m);
                edited = save = true;
            }
            kit::Hint("A new one goes over the input the playhead has reached (the first, outside a level).");

            if (edited)
                fw.markEdited();
            if (save)
                gb->saveAcFrameWindowResults();
        }

        // The Overlay card's first row, and one of Compact Mode's.
        void showWindowsRow(bool hints) {
            if (flag("Show windows",
                     hints ? "While a macro plays, markers appear once the player reaches each input. Off hides the "
                             "markers, the HUD and the L* readout"
                           : nullptr,
                     &FW::enabled, true))
                g_lstar = true;
        }

        void overlayCard() {
            auto& s = S();
            kit::BeginCard("Overlay", "What the measured windows look like over the level.");

            showWindowsRow(true);
            if (s.enabled) {
                // Default Look (Nigel's 1.7 ask, rebuilt 2026-10-27): NaN GD's look
                // drawn over the player's bands, which stay as they are
                // (analysis/ac/default_look.hpp). Saved under 1.7's keys.
                auto* gb = GucciEngine::get();
                bool lookFlipped = false;
                if (kit::FeatureBegin("Default Look",
                                      "Draws the windows like the counter in NaN GD's videos: a plain ring per input in "
                                      "the same colors, the number on its left, and the same 9-10 / 7-8 / 5-6 / 4 / 3 / 2 / 1 "
                                      "legend. Your bands, shapes, images, pulses and Circle skin are kept, just not used "
                                      "while it's on",
                                      &gb->fwDefaultLook, nullptr, &lookFlipped)) {
                    if (kit::SwitchRow("Bells",
                                       disguised() ? "Each window's own bell instead of the Default sound"
                                                   : "Each window's own bell instead of the Brrr",
                                       &gb->fwDefaultLookBells))
                        Mod::get()->setSavedValue("fw_default_look_bells", gb->fwDefaultLookBells);
                    kit::FeatureEnd();
                }
                if (lookFlipped) {
                    Mod::get()->setSavedValue("fw_default_look", gb->fwDefaultLook);
                    g_look = true;
                }
                flag("Markers", "A marker at each measured input", &FW::showMarkers, true);
                flag("Band HUD", "A running count in the corner of how many inputs of each band have been passed",
                     &FW::showHud, true);
                if (s.showHud)
                    slider("HUD size", nullptr, &FW::hudScale, "%.2fx", true);
                flag("Show desynced", "The ? marker for inputs that could not be counted. Display only",
                     &FW::showDesynced, true);
                flag("Timing readout", "Top right: the last input's window, with its precision in ms",
                     &FW::showTiming, true);
                flag("Rate readout", "Text under the windows giving the window as a Hz number", &FW::showHzReadout,
                     true);
                if (feature("Setup suffixes",
                            "Mark setup-dependent windows: ship and swing get ^, inputs resolved by the joint setup "
                            "sweep get ~",
                            &FW::markSetupVarying, true)) {
                    flag("Include hold modes",
                         "Also mark wave and robot inputs. They depend on setup much less, so off keeps wave "
                         "sections cleaner",
                         &FW::setupHoldModes, true);
                    kit::FeatureEnd();
                }
                slider("Decimals", "Places shown for sub-tick windows on the markers and in the labels",
                       &FW::subframeDecimals, "%d", true);

                kit::Section("Markers");
                if (!s.circleSkin || gb->fwDefaultLook)
                    slider("Marker radius", nullptr, &FW::markerRadius, "%.1f", true);
                slider("Label size", nullptr, &FW::markerScale, "%.2fx", true);
                slider("Ring thickness", "How thick the plain ring's line is. Shapes and images keep their own",
                       &FW::ringWidth, "%.1f", true);
                if (!gb->fwDefaultLook && feature("Circle skin",
                            "The ring grows with the window, so how tight a click is reads at a glance. Replaces the "
                            "fixed radius",
                            &FW::circleSkin, true)) {
                    slider("Base radius", "Size of a 0-frame window", &FW::circleSkinDotRadius, "%.1f", true);
                    slider("Growth per frame", nullptr, &FW::circleSkinRadiusPerFrame, "%.2f", true);
                    slider("Largest radius", nullptr, &FW::circleSkinMaxRadius, "%.0f", true);
                    kit::FeatureEnd();
                }

                messagesSection();
            }

            kit::Section("Sound");
            if (feature("Play sounds", "A band's sound when the player reaches an input in it. Muted while seeking",
                        &FW::playSounds)) {
                slider("Volume", nullptr, &FW::soundVolume, "%.2f");
                kit::FeatureEnd();
            }

            kit::EndCard();
        }

        std::string bandTitle(FrameWindowTier const& t) {
            if (!t.text.empty())
                return t.text;
            if (t.minWindow == t.maxWindow)
                return fmt::format("{:g} frame{}", t.minWindow, t.minWindow == 1.f ? "" : "s");
            return fmt::format("{:g} - {:g} frames", t.minWindow, t.maxWindow);
        }

        // GucciBot (2026-11-16): under a band's Sound or Image, your own
        // files: one picked with the file picker (copied into bands/ in the
        // config folder and set on this band), or one already there.
        bool yourFiles(FrameWindowTier& t, bandfiles::Kind kind) {
            bool const sound = kind == bandfiles::Kind::Sound;
            std::string& path = sound ? t.audioPath : t.imagePath;
            bool changed = false;
            kit::RowBegin(sound ? "Your sounds" : "Your pictures",
                          sound ? "Choose a sound file for this band: it's copied into bands/ in the mod's config "
                                  "folder. Or pick one already there (Import folder brings in a whole folder)"
                                : "Choose a picture for this band: it's copied into bands/ in the mod's config "
                                  "folder. Or pick one already there (Import folder brings in a whole folder)");
            ImGui::BeginDisabled(bandfiles::picking());
            if (kit::Button(bandfiles::picking() ? "Choosing..." : (sound ? "Choose a sound" : "Choose a picture")))
                bandfiles::pickFile(kind, t.id);
            ImGui::EndDisabled();
            auto const files = bandfiles::imported(kind);
            if (!files.empty()) {
                ImGui::SameLine();
                int at = -1;
                for (size_t i = 0; i < files.size(); ++i)
                    if (files[i] == path)
                        at = static_cast<int>(i);
                ImGui::SetNextItemWidth(std::max(80.f * look().roomScale(), kit::Avail()));
                if (kit::Dropdown(sound ? "##yoursound" : "##yourpicture", &at, files, "One already in bands/") &&
                    at >= 0 && at < static_cast<int>(files.size())) {
                    path = files[static_cast<size_t>(at)];
                    changed = true;
                }
            }
            kit::RowEnd();
            return changed;
        }

        void bandDetails(FrameWindowTier& t) {
            bool changed = false;
            // GucciBot (2026-10-23): decimal edges, after anticroom's
            // antics-counter beta.5. The buttons still step whole frames, so a
            // whole band stays whole unless a decimal is typed.
            // A sub-tick value in a gap between two bands counts in the band
            // below (Nigel's D13, 2026-11-22; analysis/ac/band_pick.hpp).
            kit::RowBegin("Window", "Smallest and largest window in this band, in frames. Whole numbers hold whole "
                                    "windows (a sub-tick 1.3 counts as 1). A decimal edge, like 0.3 to 0.5, holds "
                                    "sub-tick (CBF) values as they're printed: on the markers when Whole numbers on "
                                    "markers is off, and always in the top right readout and Copy info. A sub-tick "
                                    "value in a gap between two bands counts in the band below",
                          240.f);  // two boxes, each with - and +
            float const half = (kit::Avail() - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
            ImGui::SetNextItemWidth(half);
            changed |= ImGui::InputFloat("##min", &t.minWindow, 1.f, 100.f, "%g");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(half);
            changed |= ImGui::InputFloat("##max", &t.maxWindow, 1.f, 100.f, "%g");
            kit::RowEnd();

            kit::RowBegin("Label", "Shown instead of the frame count on the marker and in the HUD. Empty shows the "
                                   "number");
            changed |= kit::InputText("text", &t.text, "auto");
            kit::RowEnd();
            // GucciBot (2026-11-16): legend groups.
            kit::RowBegin("Legend group", "Bands with the same group share one row on the legend (and on Share my "
                                          "windows' picture), with their counts added up. The row shows the group's "
                                          "name in the first band's color. Empty gives the band its own row");
            changed |= kit::InputText("group", &t.group, "none");
            kit::RowEnd();
            kit::RowBegin("Sound", "An ogg, mp3 or wav. Relative paths look in the mod's config folder, then its "
                                   "resources. Empty plays the bundled clip for the window. A network path "
                                   "(\\\\server\\...), another kind of file or one over 32 MB is never opened");
            changed |= kit::InputText("audio", &t.audioPath, "file.ogg");
            kit::RowEnd();
            changed |= yourFiles(t, bandfiles::Kind::Sound);
            kit::RowBegin("Image", "A png or jpg drawn in place of the shape, sized by Size below. Relative paths look "
                                   "in the mod's config folder, then its resources. Empty draws the shape. A network "
                                   "path (\\\\server\\...), another kind of file or one over 32 MB is never opened");
            changed |= kit::InputText("image", &t.imagePath, "file.png");
            kit::RowEnd();
            changed |= yourFiles(t, bandfiles::Kind::Image);

            changed |= kit::SwitchRow("Pulse the marker", "It grows and settles back as it appears", &t.pulseMarker);
            changed |= kit::SwitchRow("Pulse the label", "Its text grows and settles back as it appears", &t.pulseText);
            if (t.pulseMarker || t.pulseText) {
                changed |= kit::SliderRow("Pulse size", nullptr, &t.pulseScale, 1.f, 3.f, "%.2fx");
                changed |= kit::SliderRow("Fade in", "Seconds to grow", &t.pulseIn, 0.f, 2.f, "%.2f s");
                changed |= kit::SliderRow("Hold", "Seconds at full size", &t.pulseHold, 0.f, 3.f, "%.2f s");
                changed |= kit::SliderRow("Fade out", "Seconds to settle back", &t.pulseOut, 0.f, 3.f, "%.2f s");
                // GucciBot (2026-11-16): off, the pulse keeps the band's color.
                changed |= kit::SwitchRow("Pulse color", "It turns this color as it pulses, then back. Off keeps "
                                                         "the band's own color",
                                          &t.pulseTint);
                if (t.pulseTint) {
                    ImVec4 pc(t.pulseColor[0], t.pulseColor[1], t.pulseColor[2], 1.f);
                    if (kit::ColorRow("Color", "The pulse's color. The band's opacity is kept", &pc, false)) {
                        t.pulseColor = {pc.x, pc.y, pc.z};
                        changed = true;
                    }
                }
            }

            const char* shapes[] = {"Circle", "Star", "Spiral", "Polygon"};
            const char* fills[] = {"Two outlines", "Filled", "One outline"};
            int shape = static_cast<int>(t.style.shape);
            int fill = static_cast<int>(t.style.fill);
            if (kit::DropdownRow("Shape", nullptr, &shape, shapes, 4)) {
                t.style.shape = static_cast<gbshape::Shape>(shape);
                changed = true;
            }
            if (kit::DropdownRow("Fill",
                                 t.style.shape == gbshape::Shape::Circle
                                     ? "A circle stays the plain ring unless it is Filled"
                                     : nullptr,
                                 &fill, fills, 3)) {
                t.style.fill = static_cast<gbshape::Fill>(fill);
                changed = true;
            }

            // Mirrors spawnMarker(): a circle that isn't Filled is drawn as
            // the plain ring and ignores the rest of the style.
            bool const styled = t.style.shape != gbshape::Shape::Circle || t.style.fill == gbshape::Fill::Normal;
            if (!styled && !t.imagePath.empty()) {
                // An image is sized by Size even when the shape is the plain ring.
                changed |= kit::SliderRow("Size", "Multiplies the marker radius", &t.style.sizeScale, 0.1f, 4.f,
                                          "%.2fx");
            } else if (styled) {
                if (t.style.shape == gbshape::Shape::Polygon) {
                    changed |= kit::SliderRow("Sides", nullptr, &t.style.polygonSides, 3, 12);
                    if (t.style.fill != gbshape::Fill::Normal)
                        changed |= kit::SliderRow("Corner rounding", nullptr, &t.style.polygonCornerRadius, 0.f, 1.f);
                }
                if (t.style.fill == gbshape::Fill::Normal && t.style.shape != gbshape::Shape::Spiral)
                    changed |= kit::SwitchRow("No border", "Leave off the dark edge around the fill", &t.style.noBorder);
                changed |= kit::SliderRow(t.style.fill == gbshape::Fill::Normal ? "Border" : "Line width", nullptr,
                                          &t.style.strokeSize, 0.f, 10.f, "%.1f");
                changed |= kit::SliderRow("Size", "Multiplies the marker radius", &t.style.sizeScale, 0.1f, 4.f,
                                          "%.2fx");
            }

            if (changed) {
                g_changed = true;
                g_look = true;
            }
        }

        // GucciBot (2026-11-16): bring in a folder of files, and band sound
        // packs (ui/band_files.hpp).
        void bandFilesSection() {
            kit::Section("Your files and sound packs");
            kit::Hint("Import folder copies every sound (ogg, mp3, wav) and picture (png, jpg) in a folder into bands/ "
                      "in the mod's config folder, for the bands' Sound and Image. A sound pack is your bands' sounds "
                      "in one .zip, under a name, to share or keep; importing one gives each band the pack's sound for "
                      "its window range.");
            ImGui::BeginDisabled(bandfiles::picking());
            if (kit::Button(bandfiles::picking() ? "Choosing..." : "Import folder"))
                bandfiles::pickFolder();
            ImGui::SameLine();
            if (kit::Button("Import a pack"))
                bandfiles::pickPack();
            ImGui::EndDisabled();
            kit::RowBegin("Pack name", "What Export pack calls it. An imported pack fills it in");
            kit::InputText("packname", &bandfiles::packName(), "My sounds");
            kit::RowEnd();
            if (kit::Button("Export pack")) {
                auto const res = bandfiles::exportPack(bandfiles::packName());
                bandfiles::setNote(res.ok, res.note);
            }
            if (!bandfiles::note().empty())
                kit::Note(bandfiles::note().c_str(), bandfiles::noteOk() ? Tone::Good : Tone::Bad);
        }

        void bandsCard() {
            // Every band change below sets g_changed or g_look. This card's
            // own, apart from the rest of the page's, are what the Default
            // Look offer goes on (see kLookOfferId).
            bool const changedBefore = g_changed;
            bool const lookBefore = g_look;
            g_changed = g_look = false;

            auto& tiers = S().tiers;
            // A file or pack the picker brought back (it may set a band).
            if (bandfiles::poll())
                g_look = true;
            kit::BeginCard("Bands", "Colors, labels, shapes, images, pulses and sounds by window size. Hidden bands draw no markers.");
            if (GucciEngine::get()->fwDefaultLook)
                kit::Hint(disguised() ? "Default Look is on, so the level uses NaN GD's colors and legend, with the "
                                        "Default sound or NaN GD's bells. These bands are kept, and still decide which "
                                        "inputs L* and Copy info count."
                                      : "Default Look is on, so the level uses NaN GD's colors and legend, with the "
                                        "Brrr or NaN GD's bells. These bands are kept, and still decide which inputs L* "
                                        "and Copy info count.");
            maxWindowNote();

            int removeAt = -1;
            int moveFrom = -1, moveTo = -1;
            for (size_t i = 0; i < tiers.size(); i++) {
                auto& t = tiers[i];
                ImGui::PushID(t.id);
                bool const open = g_openBands.contains(t.id);
                std::string const title = bandTitle(t);
                kit::RowBegin(title.c_str(), nullptr);
                ImVec4 colour(t.color[0], t.color[1], t.color[2], t.color[3]);
                if (kit::Color("##colour", &colour)) {
                    t.color = {colour.x, colour.y, colour.z, colour.w};
                    g_changed = g_look = true;
                }
                ImGui::SameLine(0.f, 12.f);
                if (kit::Switch("##shown", &t.showInHud))
                    g_changed = g_look = true;
                ImGui::SameLine(0.f, 12.f);
                if (kit::Button(open ? "Done" : "Edit")) {
                    if (open)
                        g_openBands.erase(t.id);
                    else
                        g_openBands.insert(t.id);
                }
                // Order matters: a window takes the first band it fits.
                ImGui::SameLine();
                ImGui::BeginDisabled(i == 0);
                if (kit::Arrow("##up", ImGuiDir_Up, "Move up"))
                    moveFrom = static_cast<int>(i), moveTo = static_cast<int>(i) - 1;
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(i + 1 == tiers.size());
                if (kit::Arrow("##down", ImGuiDir_Down, "Move down"))
                    moveFrom = static_cast<int>(i), moveTo = static_cast<int>(i) + 1;
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (kit::Button("Remove", Tone::Bad))
                    removeAt = static_cast<int>(i);
                kit::RowEnd();
                if (open) {
                    ImGui::Indent(16.f);
                    bandDetails(t);
                    ImGui::Unindent(16.f);
                    kit::Gap(0.5f);
                }
                ImGui::PopID();
            }
            if (removeAt >= 0) {
                g_openBands.erase(tiers[removeAt].id);
                tiers.erase(tiers.begin() + removeAt);
                g_changed = g_look = true;
            } else if (moveFrom >= 0) {
                std::swap(tiers[moveFrom], tiers[moveTo]);
                g_changed = g_look = true;
            }

            // Every band's sound in one press: the Brrr, or the Bells (what an
            // empty sound plays). While disguised (GBot) the Brrr is called
            // Default; the file is the same.
            if (kit::Button(disguised() ? "All Default" : "All Brrr")) {
                for (auto& t : tiers)
                    t.audioPath = "fw_default.mp3";
                g_changed = true;
            }
            ImGui::SameLine();
            if (kit::Button("All Bells")) {
                for (auto& t : tiers)
                    t.audioPath.clear();
                g_changed = true;
            }

            kit::Gap();
            // anticroom's Add Band: the next id, starting right after the
            // last band's range. Up to fwio::kMaxBands, the most a settings
            // text brings in.
            bool const full = tiers.size() >= fwio::kMaxBands;
            ImGui::BeginDisabled(full);
            bool const add = kit::Button("Add band");
            ImGui::EndDisabled();
            if (full && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                kit::Tooltip("%d bands is the most there can be.", static_cast<int>(fwio::kMaxBands));
            if (add && !full) {
                FrameWindowTier nt;
                nt.id = 1;
                for (auto const& x : tiers)
                    nt.id = std::max(nt.id, x.id + 1);
                if (!tiers.empty()) {
                    nt.minWindow = std::min(std::floor(tiers.back().maxWindow) + 1.f,
                                            static_cast<float>(fwstore::kBandWindowMax));
                    nt.maxWindow = nt.minWindow;
                }
                tiers.push_back(nt);
                g_openBands.insert(nt.id);
                g_changed = g_look = true;
            }
            // GucciBot (2026-10-23): anticroom's antics-counter beta.5 has a
            // Sort by Window beside the arrows. Smallest window first, ties
            // by the largest; stable, so equal bands keep their order. Ids go
            // with their bands, so open editors and HUD counts stay right.
            ImGui::SameLine();
            if (kit::Button("Sort by window")) {
                std::stable_sort(tiers.begin(), tiers.end(), [](FrameWindowTier const& a, FrameWindowTier const& b) {
                    if (a.minWindow != b.minWindow)
                        return a.minWindow < b.minWindow;
                    return a.maxWindow < b.maxWindow;
                });
                g_changed = g_look = true;
            }
            if (ImGui::IsItemHovered())
                kit::Tooltip("Smallest window first. A window takes the first band it fits, so where bands "
                             "overlap this changes which one it lands in.");
            ImGui::SameLine();
            if (kit::Button("Reset bands")) {
                fwstore::resetBands();
                g_openBands.clear();
                g_look = true;
            }
            bandFilesSection();
            kit::EndCard();

            if ((g_changed || g_look) && GucciEngine::get()->fwDefaultLook && !g_lookOffered)
                g_lookOfferWanted = true;
            g_changed |= changedBefore;
            g_look |= lookBefore;
        }

        void precisionCard() {
            auto& fw = analyzer();
            auto* solver = lstar::Solver::get();

            kit::BeginCard("Precision (L*)",
                           "NaN GD's L* (nandl.pages.dev): the precision needed for a run of these windows to be "
                           "expected within the target time. Higher means more precise, which isn't the same as harder.");

            // Any change in this card (the switches, the inputs, the readout
            // being turned on) leaves the solved number stale.
            bool const changedBefore = g_changed;
            if (feature("L*", nullptr, &FW::lstarEnabled)) {
                if (solver->running()) {
                    kit::Progress(solver->progress() / 100.f,
                                  fmt::format("Solving L* {:.0f}%", solver->progress()).c_str());
                    kit::Gap(0.25f);
                    if (kit::Button("Cancel"))
                        solver->cancel();
                } else {
                    auto const& res = solver->result();
                    if (res.m_ok)
                        kit::Label(fmt::format("L* {:.3f}{}", res.m_value, solver->dirty() ? "  (stale)" : "").c_str(),
                                   solver->dirty() ? Tone::Warn : Tone::Accent);
                    bool const canSolve = !fw.running() && !fw.results().empty();
                    if (canSolve) {
                        if (kit::Button("Solve L*"))
                            solveLStar();
                    } else if (!res.m_ok) {
                        kit::Hint("Measure a macro first.");
                    }
                }

                number("Target time", "Seconds the run should be expected within", &FW::lstarTarget, 60.0, "%.0f s");
                number("Respawn time", "Seconds lost per death", &FW::lstarRespawn, 0.05, "%.2f s");

                // The three penalty terms, each with NaN GD's coefficient as
                // its default (see shim.hpp).
                if (feature("Nerve", "Counts each window as tighter the further into the run (in seconds) it comes",
                            &FW::lstarUseNerve)) {
                    number("Nerve k", nullptr, &FW::lstarNerve, 0.0001, "%.6f");
                    kit::FeatureEnd();
                }
                if (feature("Fatigue", "Counts each window as tighter the more inputs came before it", &FW::lstarUseFatigue)) {
                    number("Fatigue k", nullptr, &FW::lstarFatigue, 0.0001, "%.6f");
                    kit::FeatureEnd();
                }
                if (feature("CPS", "Counts an input as tighter the sooner it follows the one before", &FW::lstarUseCps)) {
                    number("CPS k", nullptr, &FW::lstarCps, 0.001, "%.4f");
                    kit::FeatureEnd();
                }

                if (feature("In-level readout",
                            "Bottom left, the way NaN shows it: how far through the level's precision the player "
                            "is, over the running value",
                            &FW::lstarHud)) {
                    slider("Readout size", nullptr, &FW::lstarHudScale, "%.2fx");
                    kit::FeatureEnd();
                }
                kit::FeatureEnd();
            }
            if (g_changed && !changedBefore)
                g_lstar = true;
            kit::EndCard();
        }

        // Calculate's own count for a mark, in frames: the sub-tick window
        // when it measured one.
        float strictOf(FrameWindowMark const& mk) {
            float const v = mk.cbf && mk.subframe > 0.f ? mk.subframe : static_cast<float>(mk.window);
            return std::round(v * 100.f) / 100.f;
        }

        // A label of `frames`: whole frames as a window, anything else as a
        // sub-tick one.
        void labelWith(FrameWindowAnalyzer& fw, FrameWindowAnalyzer::PlayheadInput const& in, float frames) {
            bool const whole = std::fabs(frames - std::round(frames)) < 0.005f;
            fw.applyLabelTo(in, whole ? static_cast<int>(std::lround(frames)) : 0, whole ? 0.f : frames);
        }

        // GucciBot (2026-10-23): the table below in pages, and a delete for a
        // whole page's windows (anticroom's antics-counter beta.5 changelog).
        // What to delete is kept from the press until the confirm answers,
        // since the table can change in between, with the macro it was for.
        constexpr size_t kTablePage = 50;
        constexpr const char* kDeletePageId = "##fw-delete-page";
        std::vector<FrameWindowAnalyzer::PlayheadInput> g_pageToDelete;
        std::string g_pageToDeleteText;
        std::string g_pageToDeleteMacro;
        bool g_askDeletePage = false;

        // GucciBot (2026-11-10, Nigel's idea; it also covers antics-counter's
        // Place Markers): one window, typed once, for every input in the
        // Every input table, each marked by hand. With the frames and macro
        // it was pressed for, kept until the confirm answers.
        constexpr const char* kSetAllId = "##fw-set-all";
        // GucciBot (2026-11-29, Nigel): decimals too, the way a row takes
        // them (labelWith: a whole number is a whole-frame window, anything
        // else a sub-tick one). Kept to the 2 places the table shows, from
        // 0.01 up to the largest window a band edge or the playhead's label
        // takes.
        constexpr double kSetAllLowest = 0.01;
        constexpr double kSetAllHighest = fwstore::kBandWindowMax;
        double setAllValue(double v) {
            if (!std::isfinite(v))
                return 1.0;
            return std::clamp(std::round(v * 100.0) / 100.0, kSetAllLowest, kSetAllHighest);
        }
        double g_setAllFrames = 1.0;
        double g_setAllPending = 0.0;
        size_t g_setAllReplacing = 0;
        std::string g_setAllMacro;
        bool g_askSetAll = false;
        size_t g_setAllMeasured = 0;
        // The releases it leaves as they are (setAllTakes), for the confirm
        // or, with nothing to replace, a line under the button for that macro.
        size_t g_setAllLeftOut = 0;
        bool g_setAllRan = false;
        std::string g_setAllNote;
        std::string g_setAllNoteMacro;
        // Set with nothing to replace: done after the table, not in it, as
        // the rest of the table draws from rows taken before the change.
        bool g_setAllNow = false;

        // What tells one macro from another while a confirm is up. The name
        // alone doesn't: a fresh recording keeps the loaded macro's name.
        std::string macroKey() {
            auto const& actions = ::Bot::get()->replaySystem().m_actionAtom.m_actions;
            return fmt::format("{}|{}|{}|{}", GucciEngine::get()->replayName, actions.size(),
                               actions.empty() ? -1 : static_cast<long long>(actions.front().m_frame),
                               actions.empty() ? -1 : static_cast<long long>(actions.back().m_frame));
        }

        // GucciBot (2026-11-29, Nigel's report): the rows Set every window
        // gives its window to. Every press, and a release only when Calculate
        // counted it: a mark it measured (the Releases settings and the
        // orb-aware skip pick which, at run time). Any other release stays as
        // it is, a window typed there too (a player may know a release matters
        // that Calculate skips). Before a run no release has one: presses only.
        bool setAllTakes(FrameWindowAnalyzer const& fw, FrameWindowAnalyzer::PlayheadInput const& in) {
            if (!in.release)
                return true;
            auto const& results = fw.results();
            if (in.mark < 0 || in.mark >= static_cast<int>(results.size()))
                return false;
            auto const& mk = results[static_cast<size_t>(in.mark)];
            return !mk.manual || mk.hadAuto;
        }

        // Whether Calculate has measured any window of this macro yet.
        bool setAllRan(FrameWindowAnalyzer const& fw) {
            for (auto const& mk : fw.results())
                if (!mk.manual || mk.hadAuto)
                    return true;
            return false;
        }

        // The releases left as they are, in one sentence.
        std::string setAllLeftOutText(size_t n, bool ran) {
            std::string const what = fmt::format("{} release{} {} as {}", n, n == 1 ? "" : "s",
                                                 n == 1 ? "stays" : "stay", n == 1 ? "it is" : "they are");
            if (!ran)
                return what + ": Calculate hasn't run yet, so it can't tell which releases count.";
            return what + fmt::format(": Calculate doesn't count {} (the Releases settings under Measurement say "
                                      "which count).",
                                      n == 1 ? "it" : "them");
        }

        // Every row of the table setAllTakes gets `frames`, by hand
        // (labelWith, as typing it into each row would). Last frame first: a new window goes in
        // after every window at or before its frame, so the marks of the rows
        // still to do (at or before it) stay where allInputs found them.
        // Returns how many rows it set.
        size_t setEveryWindow(FrameWindowAnalyzer& fw, double frames, bool releases) {
            frames = setAllValue(frames);
            if (fw.running())
                return 0;
            auto rows = fw.allInputs(releases);
            rows.erase(std::remove_if(rows.begin(), rows.end(),
                                      [&](FrameWindowAnalyzer::PlayheadInput const& in) { return !setAllTakes(fw, in); }),
                       rows.end());
            std::stable_sort(rows.begin(), rows.end(),
                             [](FrameWindowAnalyzer::PlayheadInput const& a,
                                FrameWindowAnalyzer::PlayheadInput const& b) { return a.frame > b.frame; });
            for (auto const& in : rows)
                labelWith(fw, in, static_cast<float>(frames));
            if (!rows.empty()) {
                // Labels are results: kept with the macro, and L* moves.
                GucciEngine::get()->saveAcFrameWindowResults();
                lstar::Solver::get()->markDirty();
            }
            return rows.size();
        }

        // Manual Frame Windows (the old menu's table, Juice's idea), rebuilt
        // 2026-10-21: every input of the macro, its window -- Calculate's, or
        // one typed in -- and Calculate's suggestion where a suspicious click
        // has one. A typed window survives the next run; Clear goes back to
        // Calculate's own count.
        void windowsTable() {
            auto* gb = GucciEngine::get();
            auto& fw = analyzer();
            auto& s = S();
            static bool s_onlySuggested = false;
            static int s_page = 0;
            static int s_drawnPage = -1;

            auto const rows = fw.allInputs(s.labelReleases);
            auto const& results = fw.results();
            auto const suggested = [&](FrameWindowAnalyzer::PlayheadInput const& in) {
                if (in.mark < 0 || in.mark >= static_cast<int>(results.size()))
                    return false;
                auto const& mk = results[static_cast<size_t>(in.mark)];
                return mk.suggestion > strictOf(mk) + 0.01f;
            };

            kit::Section("Every input");
            if (rows.empty()) {
                kit::Hint("Load a macro to see its inputs here.");
                return;
            }
            kit::Hint("Type a window into any row, then Enter (0 clears it). A window you type stays through the next "
                      "Calculate run; Clear goes back to Calculate's own count.");

            // Set every window to x (2026-11-10).
            {
                ImGui::BeginDisabled(fw.running());
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted("Set every window to");
                ImGui::SameLine();
                // Room for "999.00" and the - and + buttons, at any menu size.
                ImGuiStyle const& st = ImGui::GetStyle();
                float const boxW = std::max(110.f, ImGui::CalcTextSize("999.00").x + st.FramePadding.x * 2.f +
                                                       (ImGui::GetFrameHeight() + st.ItemInnerSpacing.x) * 2.f + 8.f);
                kit::NextLineIfFull(boxW);
                ImGui::SetNextItemWidth(boxW);
                // The buttons step a tenth (a whole frame with Ctrl); a
                // typed value can have 2 places.
                if (ImGui::InputDouble("##fw-set-all-frames", &g_setAllFrames, 0.1, 1.0, "%.2f"))
                    g_setAllFrames = setAllValue(g_setAllFrames);
                // For the menu probe (gucci_ui lists it, gucci_ui_press types
                // into it): a raw box with no label of its own isn't listed.
                if (probe::on())
                    probe::input("##fw-set-all-frames", matjson::Value(g_setAllFrames), "Set every window to");
                ImGui::SameLine();
                kit::NextLineIfFull(ImGui::CalcTextSize("frames").x);
                ImGui::TextUnformatted("frames");
                ImGui::SameLine();
                if (kit::Button("Set")) {
                    // The windows it would replace, one a window: typed by
                    // hand, and Calculate's own (a re-run keeps typed
                    // windows, so it can't undo this).
                    // Only the rows it sets (setAllTakes).
                    std::set<int> manual, measured;
                    size_t leftOut = 0;
                    for (auto const& in : rows) {
                        if (!setAllTakes(fw, in)) {
                            leftOut++;
                            continue;
                        }
                        if (in.mark >= 0 && in.mark < static_cast<int>(results.size()))
                            (results[static_cast<size_t>(in.mark)].manual ? manual : measured).insert(in.mark);
                    }
                    g_setAllPending = setAllValue(g_setAllFrames);
                    g_setAllMacro = macroKey();
                    g_setAllLeftOut = leftOut;
                    g_setAllRan = setAllRan(fw);
                    g_setAllNote.clear();
                    if (manual.empty() && measured.empty()) {
                        g_setAllNow = true;
                    } else {
                        g_setAllReplacing = manual.size();
                        g_setAllMeasured = measured.size();
                        g_askSetAll = true;
                    }
                }
                ImGui::EndDisabled();
                kit::Hint("Gives every press in this table that window, by hand, and only the releases Calculate "
                          "counted (the Releases settings under Measurement say which; before a run it can't tell, so "
                          "presses only). A decimal, like 1.5, gives sub-tick windows, as it does typed into a row. 1 "
                          "gives placeholder 1-frame windows to edit one by one. Clear on a row puts Calculate's own "
                          "count back.");
                // A run changes which releases count: the line goes with it.
                if (fw.running())
                    g_setAllNote.clear();
                if (!g_setAllNote.empty() && g_setAllNoteMacro == macroKey())
                    kit::Note(g_setAllNote.c_str());
            }

            int waiting = 0;
            for (auto const& in : rows)
                if (suggested(in))
                    waiting++;
            if (waiting > 0)
                kit::Note(fmt::format("{} suspicious click{} came out wider with the inputs around {} moved: the My "
                                      "suggestion column has {}.",
                                      waiting, waiting == 1 ? "" : "s", waiting == 1 ? "it" : "them",
                                      waiting == 1 ? "it" : "them")
                              .c_str(),
                          Tone::Accent);
            if (kit::SwitchRow("Only rows with a suggestion", nullptr, &s_onlySuggested))
                s_page = 0;

            std::vector<size_t> shown;
            for (size_t i = 0; i < rows.size(); i++)
                if (!s_onlySuggested || suggested(rows[i]))
                    shown.push_back(i);

            // Pages of the rows shown, so after the filter above.
            size_t const pages = std::max<size_t>(1, (shown.size() + kTablePage - 1) / kTablePage);
            s_page = std::clamp(s_page, 0, static_cast<int>(pages) - 1);
            size_t const first = static_cast<size_t>(s_page) * kTablePage;
            size_t const last = std::min(shown.size(), first + kTablePage);
            if (pages > 1) {
                ImGui::BeginDisabled(s_page == 0);
                if (kit::Button("Prev"))
                    s_page--;
                ImGui::EndDisabled();
                ImGui::SameLine();
                std::string const which = fmt::format("Page {} of {}", s_page + 1, pages);
                kit::NextLineIfFull(ImGui::CalcTextSize(which.c_str()).x);
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(which.c_str());
                ImGui::SameLine();
                ImGui::BeginDisabled(s_page + 1 >= static_cast<int>(pages));
                if (kit::Button("Next"))
                    s_page++;
                ImGui::EndDisabled();
            }

            // What a row asked for is done after the table is drawn: it changes
            // the results the table is reading.
            enum class Act { None, Set, Clear };
            Act act = Act::None;
            FrameWindowAnalyzer::PlayheadInput actOn;
            float actValue = 0.f;

            ImGuiTableFlags const flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit;
            float const rowH = ImGui::GetFrameHeightWithSpacing();
            // Past 1.40x Text size the table and its window box grow with the
            // text (Look::roomScale), so as many rows show and "999.00" fits.
            float const grow = look().roomScale();
            float const height = std::min(380.f * grow, rowH * (static_cast<float>(last - first) + 1.5f));
            // ... and on a page too narrow for its columns then (a tablet, a
            // small game window) it scrolls sideways: the last ones were
            // squeezed shut.
            float const wide = ImGui::GetFontSize() * 23.f;  // as wide as at 1.40x, for the text
            bool const sideways = grow > 1.f && kit::Avail() < wide;
            if (ImGui::BeginTable("##fwtable", 7, sideways ? flags | ImGuiTableFlags_ScrollX : flags,
                                  ImVec2(0.f, height), sideways ? wide : 0.f)) {
                // Another page starts at its top.
                if (s_drawnPage != s_page) {
                    ImGui::SetScrollY(0.f);
                    s_drawnPage = s_page;
                }
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("#");
                ImGui::TableSetupColumn("Frame");
                ImGui::TableSetupColumn("Input");
                ImGui::TableSetupColumn("Window");
                ImGui::TableSetupColumn("From");
                ImGui::TableSetupColumn("My suggestion", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("");
                ImGui::TableHeadersRow();

                ImGuiListClipper clip;
                clip.Begin(static_cast<int>(last - first));
                while (clip.Step()) {
                    for (int r = clip.DisplayStart; r < clip.DisplayEnd; r++) {
                        auto const& in = rows[shown[first + static_cast<size_t>(r)]];
                        FrameWindowMark const* mk =
                            in.mark >= 0 && in.mark < static_cast<int>(results.size())
                                ? &results[static_cast<size_t>(in.mark)]
                                : nullptr;
                        ImGui::PushID(static_cast<int>(in.frame * 4u + (in.player2 ? 2u : 0u) + (in.release ? 1u : 0u)));
                        ImGui::TableNextRow();

                        ImGui::TableNextColumn();
                        ImGui::Text("%d", in.number);
                        ImGui::TableNextColumn();
                        ImGui::Text("%u", in.frame);
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(
                            fmt::format("{}{}", in.player2 ? "P2 " : "", in.release ? "release" : "press").c_str());

                        ImGui::TableNextColumn();
                        float value = mk ? strictOf(*mk) : 0.f;
                        ImGui::SetNextItemWidth(72.f * grow);
                        ImGui::BeginDisabled(fw.running());
                        ImGui::InputFloat("##w", &value, 0.f, 0.f, "%.2f");
                        if (ImGui::IsItemDeactivatedAfterEdit() && act == Act::None) {
                            act = value > 0.f ? Act::Set : Act::Clear;
                            actOn = in;
                            actValue = value;
                        }
                        ImGui::EndDisabled();

                        ImGui::TableNextColumn();
                        ImGui::TextDisabled("%s", !mk                ? "-"
                                                  : mk->manual       ? "By hand"
                                                  : mk->desynced     ? "Desynced"
                                                  : mk->steered      ? "Calculate, steered"
                                                                     : "Calculate");
                        // GucciBot (2026-11-10): Ship Steering.
                        if (mk && !mk->manual && mk->steered && ImGui::IsItemHovered())
                            kit::Tooltip("Ship steering: %d shift%s of this ship input counted because taps "
                                         "got it back to the macro's inputs, and it survived the next "
                                         "click on them",
                                         mk->steerSaved, mk->steerSaved == 1 ? "" : "s");

                        ImGui::TableNextColumn();
                        if (mk && suggested(in)) {
                            ImGui::TextColored(look().pal.accent, "%s",
                                               fmt::format("{:g}{} frames", mk->suggestion,
                                                           mk->suggestAtLeast ? "+" : "")
                                                   .c_str());
                            if (ImGui::IsItemHovered() && mk->suggestAlignments == 1)
                                kit::Tooltip("My suggestion is %g frames%s (Calculate counts %g): the input after "
                                             "it is what pins this one, and with that one free to move a little too, "
                                             "this one has that much room.",
                                             mk->suggestion, mk->suggestAtLeast ? " or more" : "", strictOf(*mk));
                            else if (ImGui::IsItemHovered())
                                kit::Tooltip("My suggestion is %g frames (Calculate counts %g): with the input "
                                             "before it moved across its own window, %.0f%% of %d positions "
                                             "give it that (Juice's Alignment-Independent method).",
                                             mk->suggestion, strictOf(*mk), mk->suggestCoverage * 100.f,
                                             mk->suggestAlignments);
                            ImGui::SameLine();
                            ImGui::BeginDisabled(fw.running());
                            if (ImGui::SmallButton("Use") && act == Act::None) {
                                act = Act::Set;
                                actOn = in;
                                actValue = mk->suggestion;
                            }
                            ImGui::EndDisabled();
                        }

                        ImGui::TableNextColumn();
                        if (mk && mk->manual) {
                            ImGui::BeginDisabled(fw.running());
                            if (ImGui::SmallButton("Clear") && act == Act::None) {
                                act = Act::Clear;
                                actOn = in;
                            }
                            ImGui::EndDisabled();
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::EndTable();
            }

            bool changed = false;
            if (act != Act::None) {
                labelWith(fw, actOn, act == Act::Set ? actValue : 0.f);
                changed = true;
            }
            if (waiting > 1) {
                ImGui::BeginDisabled(fw.running());
                if (kit::Button(fmt::format("Use all {} suggestions", waiting).c_str())) {
                    // One at a time, finding each again: every label can move
                    // the results.
                    struct Want {
                        uint32_t frame;
                        bool player2, release;
                        float value;
                    };
                    std::vector<Want> wants;
                    for (auto const& in : rows)
                        if (suggested(in))
                            wants.push_back({in.frame, in.player2, in.release,
                                             results[static_cast<size_t>(in.mark)].suggestion});
                    for (auto const& w : wants) {
                        int mark = -1;
                        auto const& now = fw.results();
                        for (size_t k = 0; k < now.size(); k++)
                            if (now[k].frame == w.frame && now[k].player2 == w.player2 && now[k].release == w.release) {
                                mark = static_cast<int>(k);
                                break;
                            }
                        labelWith(fw, {true, w.frame, w.player2, w.release, 0, mark}, w.value);
                    }
                    changed = true;
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
            }

            // Every window on this page, after a confirm (see confirms()).
            std::vector<FrameWindowAnalyzer::PlayheadInput> onPage;
            for (size_t r = first; r < last; r++)
                if (rows[shown[r]].mark >= 0)
                    onPage.push_back(rows[shown[r]]);
            ImGui::BeginDisabled(fw.running() || onPage.empty());
            if (kit::Button("Delete this page's windows", Tone::Bad)) {
                int const a = rows[shown[first]].number;
                int const b = rows[shown[last - 1]].number;
                g_pageToDeleteText = fmt::format(
                    "Every window on this page ({}) goes, typed ones included, here and in the copy saved next to "
                    "the macro. This can't be undone; the next Calculate run measures them again.",
                    a == b ? fmt::format("input {}", a) : fmt::format("inputs {} to {}", a, b));
                g_pageToDelete = std::move(onPage);
                g_pageToDeleteMacro = gb->replayName;
                g_askDeletePage = true;
            }
            ImGui::EndDisabled();

            if (changed) {
                // Labels are results: kept with the macro, and L* moves.
                gb->saveAcFrameWindowResults();
                lstar::Solver::get()->markDirty();
            }
        }

        void labellingSection() {
            auto* gb = GucciEngine::get();
            auto& fw = analyzer();
            auto& s = S();

            kit::Section("At the playhead");
            kit::Hint("Pause on an input in the level and give it a window by hand, or measure just the last few, "
                      "without running a whole Calculate.");

            auto const in = fw.playheadInput();
            if (in.valid) {
                kit::Hint(fmt::format("Input {} at frame {}{}{}", in.number, in.frame, in.player2 ? ", player 2" : "",
                                      in.release ? ", release" : "")
                              .c_str());
                if (in.mark >= 0 && in.mark < static_cast<int>(fw.results().size())) {
                    auto const& mk = fw.results()[static_cast<size_t>(in.mark)];
                    if (mk.suggestion > strictOf(mk) + 0.01f) {
                        kit::Note((mk.suggestAlignments == 1
                                       ? fmt::format("Calculate counts {:g}. My suggestion is {:g} frames{}: the "
                                                     "input after it is what pins this one, and with that one free to "
                                                     "move a little too, this one has that much room.",
                                                     strictOf(mk), mk.suggestion, mk.suggestAtLeast ? " or more" : "")
                                       : fmt::format("Calculate counts {:g}. My suggestion is {:g} frames: with the "
                                                     "input before it moved across its own window, {:.0f}% of {} "
                                                     "positions give this one {:g} (Juice's Alignment-Independent "
                                                     "method).",
                                                     strictOf(mk), mk.suggestion, mk.suggestCoverage * 100.f,
                                                     mk.suggestAlignments, mk.suggestion))
                                      .c_str(),
                                  Tone::Accent);
                        ImGui::BeginDisabled(fw.running());
                        if (kit::Button("Use my suggestion", Tone::Accent)) {
                            labelWith(fw, in, mk.suggestion);
                            gb->saveAcFrameWindowResults();
                            lstar::Solver::get()->markDirty();
                        }
                        ImGui::EndDisabled();
                    } else {
                        kit::Hint(fmt::format("Calculate counts {:g}.", strictOf(mk)).c_str());
                    }
                }
            } else {
                kit::Hint("No input at or before the playhead.");
            }

            slider("Window", "The window to give it. 0 with no sub-tick value removes its label", &FW::labelWindow,
                   "%d frames");
            slider("Sub-tick window", "A fractional window instead; 0 uses the whole number above", &FW::labelCbf,
                   "%.2f");
            kit::RowBegin("Label it", nullptr);
            ImGui::BeginDisabled(fw.running() || !in.valid);
            if (kit::Button("Apply label")) {
                fw.applyLabel(s.labelWindow, s.labelCbf);
                // Labels are results: keep them with the macro the way a
                // finished run's are, and the L* number no longer matches.
                gb->saveAcFrameWindowResults();
                lstar::Solver::get()->markDirty();
            }
            ImGui::EndDisabled();
            kit::RowEnd();

            slider("Inputs to test", "How many inputs back from the playhead to measure", &FW::labelTestCount, "%d");
            kit::RowBegin("Measure them", "Measures just those inputs, then plays back to where you were");
            // A Calculate run, so not under Legit only (it said "Switch to
            // playback mode first", Legit only having refused the mode).
            ImGui::BeginDisabled(fw.running() || fw.returning() || !in.valid || !PlayLayer::get() || legit::on());
            if (kit::Button("Test")) {
                auto const r = fw.testPlayhead(PlayLayer::get(), s.labelTestCount);
                gb->fwAcReport = r.message;
                gb->fwAcOk = r.ok;
            }
            ImGui::EndDisabled();
            kit::RowEnd();
            if (legit::on())
                kit::Hint(legit::kReason);
        }

        // Windows by hand, out where it can be found (it was inside Advanced;
        // Nigel, 2026-10-21, couldn't find it): the suggestions and the
        // playhead labelling.
        void byHandCard() {
            kit::BeginCard("Windows by hand", "Every input's window, Calculate's or yours, and Calculate's "
                                              "suggestions for the suspicious ones.");
            flag("Include releases", "List releases as inputs too, here and at the playhead", &FW::labelReleases);
            windowsTable();
            labellingSection();
            kit::EndCard();
        }

        // ---- Import and export (GucciBot, 2026-11-29, Denis's ask)
        //
        // Every setting on this page but Advanced's speed and debug ones
        // (fwio::kLocalOnly, which stay on the device), bands included, as one text
        // (fwstore::exportText): on the clipboard to share in Discord, or in a
        // file under calculate settings/ in the save folder, as Share my
        // windows and the band packs keep theirs. Reading one back works out
        // first what it changes (fwstore::planImport) and asks, with the
        // count; nothing changes without the press.

        namespace fs = std::filesystem;
        namespace gfile = geode::utils::file;

        constexpr const char* kImportId = "##fw-import";
        std::string g_importText;     // waiting for the confirm
        std::string g_importFrom;     // the file it came from; "" for the clipboard
        std::string g_importTitle;
        std::string g_importMessage;
        bool g_askImport = false;
        std::string g_ioNote;         // the card's note after a copy, paste, export or import
        Tone g_ioTone = Tone::Muted;
        // GucciBot (2026-12-22): a preset (presetsCard) is an import too, and
        // says how it went on its own card, but not under the GBot disguise
        // when it's the one that names GucciBot's maker.
        fwpresets::Preset const* g_importPreset = nullptr;
        std::string g_presetNote;
        Tone g_presetTone = Tone::Muted;
        bool g_presetNoteNamed = false;

        void importNote(std::string text, Tone tone) {
            (g_importPreset ? g_presetNote : g_ioNote) = std::move(text);
            (g_importPreset ? g_presetTone : g_ioTone) = tone;
            if (g_importPreset)
                g_presetNoteNamed = g_importPreset->named;
        }

        fs::path settingsFolder() { return gucci::stdPath(Mod::get()->getSaveDir()) / "calculate settings"; }

        std::string plural(int n, char const* one, char const* many) {
            return fmt::format("{} {}", n, n == 1 ? one : many);
        }

        // What a plan skipped or clamped, as sentences ("" for nothing).
        std::string skippedText(fwstore::ImportPlan const& p) {
            std::string out;
            if (p.unknown > 0)
                out += fmt::format(" {} this version doesn't have {} skipped.",
                                   plural(p.unknown, "setting", "settings"), p.unknown == 1 ? "is" : "are");
            if (p.unreadable > 0)
                out += fmt::format(" {} couldn't be read and {} as {}.", plural(p.unreadable, "setting", "settings"),
                                   p.unreadable == 1 ? "stays" : "stay", p.unreadable == 1 ? "it is" : "they are");
            if (p.clamped > 0)
                out += fmt::format(" {} out of range {} set to the nearest value allowed.",
                                   plural(p.clamped, "number", "numbers"), p.clamped == 1 ? "is" : "are");
            if (p.localOnly > 0)
                out += " Advanced's speed and debug settings stay as they are on this device.";
            return out;
        }

        // A text read from the clipboard or a file: what it would change,
        // then the confirm (or a note when it changes nothing or can't be read).
        void stageImport(std::string text, std::string from, fwpresets::Preset const* preset = nullptr) {
            g_importPreset = preset;
            auto const plan = fwstore::planImport(text);
            bool const pasted = from.empty();
            std::string const where = pasted ? std::string("The clipboard") : from;
            std::string problem;
            switch (plan.error) {
                case fwstore::ImportError::None:
                    break;
                case fwstore::ImportError::Empty:
                    problem = pasted ? std::string("The clipboard has no text: copy the settings text first.")
                                     : fmt::format("{} is empty.", from);
                    break;
                case fwstore::ImportError::TooLong:
                    problem = fmt::format("{} is far too long to be Calculate settings.",
                                          pasted ? std::string("The text on the clipboard") : from);
                    break;
                case fwstore::ImportError::NotJson:
                    problem = fmt::format("{} doesn't hold Calculate settings: the text isn't JSON, or part of it is "
                                          "missing.{}",
                                          where, pasted ? " Copy all of it and try again." : "");
                    break;
                case fwstore::ImportError::NotSettings:
                    problem = fmt::format("{} holds some other JSON, not Calculate settings. Copy settings and Export "
                                          "to file make the text this reads.",
                                          where);
                    break;
            }
            if (!problem.empty()) {
                importNote(std::move(problem), Tone::Bad);
                return;
            }
            if (plan.changed == 0) {
                importNote((pasted ? std::string("Nothing to change: the pasted settings are the ones you have.")
                                   : fmt::format("Nothing to change: the settings in {} are the ones you have.", from)) +
                               skippedText(plan),
                           Tone::Muted);
                return;
            }
            g_importTitle = fmt::format("Change {}?", plural(plan.changed, "Calculate setting", "Calculate settings"));
            // For a paste, only Export to file: Copy settings would put yours
            // on the clipboard over the text being pasted.
            g_importMessage = fmt::format("They come from {}{}. Settings it doesn't have stay as they are.{} To keep "
                                          "a copy of yours, press Cancel, then {}.",
                                          pasted ? std::string("the pasted text") : from,
                                          plan.bandsChanged ? ", and the bands are among them" : "",
                                          skippedText(plan),
                                          pasted ? "Export to file" : "Copy settings or Export to file");
            g_importText = std::move(text);
            g_importFrom = std::move(from);
            g_askImport = true;
        }

        // GucciBot (2026-12-22): the built-in presets (ac/fw_presets.hpp), each
        // with its sentence under it. A press is an import of the preset's
        // text, so it asks first, with the count. Speed's goes by the bands.
        void presetsCard() {
            bool const running = analyzer().running();
            kit::BeginCard("Presets", "Ready-made settings. A press says how many would change and asks first.");
            // Four in a row where each sentence has room, otherwise two or one,
            // the rows apart enough to see which sentence is whose.
            int const fit = static_cast<int>(kit::Avail() / (ImGui::GetFontSize() * 11.f));
            ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(ImGui::GetStyle().CellPadding.x, 5.f));
            if (ImGui::BeginTable("##fw-presets", fit >= 4 ? 4 : std::clamp(fit, 1, 2),
                                  ImGuiTableFlags_SizingStretchSame)) {
                for (auto const& p : fwpresets::kPresets) {
                    if (p.named && disguised())
                        continue;
                    ImGui::TableNextColumn();
                    ImGui::BeginDisabled(running);
                    if (kit::Button(p.name, Tone::Plain, -1.f))
                        stageImport(fwpresets::textFor(p, inShownBand), p.from, &p);
                    ImGui::EndDisabled();
                    kit::Hint(fwpresets::hintFor(p, inShownBand).c_str());
                }
                ImGui::EndTable();
            }
            ImGui::PopStyleVar();
            if (running)
                kit::Hint("Presets wait for the run to finish.");
            if (!g_presetNote.empty() && !(g_presetNoteNamed && disguised()))
                kit::Note(g_presetNote.c_str(), g_presetTone);
            kit::EndCard();
        }

        // Saved as "Calculate settings <date> <time>.json", never over a file
        // already there.
        void exportToFile() {
            std::string const text = fwstore::exportText(4);
            std::time_t const now = std::time(nullptr);
            std::tm tm{};
#if defined(_WIN32)
            localtime_s(&tm, &now);
#else
            localtime_r(&now, &tm);
#endif
            char stamp[32];
            std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H%M%S", &tm);
            std::error_code ec;
            fs::create_directories(settingsFolder(), ec);
            fs::path out = settingsFolder() / fmt::format("Calculate settings {}.json", stamp);
            for (int n = 2; fs::exists(out, ec) && n < 100; ++n)
                out = settingsFolder() / fmt::format("Calculate settings {} ({}).json", stamp, n);
            std::ofstream f(out, std::ios::binary | std::ios::trunc);
            if (f)
                f.write(text.data(), static_cast<std::streamsize>(text.size()));
            f.close();
            if (!f) {
                g_ioNote = fmt::format("Couldn't save the file in {}.", gucci::pathToString(settingsFolder()));
                g_ioTone = Tone::Bad;
                return;
            }
            g_ioNote = fmt::format("Saved to {}. Import from file reads it back.", gucci::pathToString(out));
            g_ioTone = Tone::Muted;
        }

        // The picker for Import from file, by the themes page's rules (after
        // issue #1): file::pick is awaited only in an arc coroutine, a pick
        // that's waiting is never cancelled or started twice, and the result
        // reaches the page by value through a main-thread call.
        struct PickedSettings {
            bool ready = false;
            std::optional<fs::path> path;  // nullopt: the dialog was cancelled
            std::string error;
        };
        PickedSettings s_pickedSettings;
        bool s_settingsPicking = false;

        arc::Future<int> pickSettingsTask() {
            gfile::FilePickOptions options;
            // A Discord message this long arrives as message.txt.
            options.filters.push_back({"Calculate settings", {"*.json", "*.txt"}});
#if defined(GEODE_IS_DESKTOP)
            // Opens where Export to file saves (Windows and macOS only, as the
            // band files' picker: Android and iOS don't open at a folder).
            std::error_code ec;
            fs::create_directories(settingsFolder(), ec);
            if (fs::is_directory(settingsFolder(), ec))
                options.defaultPath = gucci::geodePath(std::optional<fs::path>(settingsFolder()));
#endif
            gfile::PickResult result = co_await gfile::pick(gfile::PickMode::OpenFile, options);
            // Windows fails the whole pick, before the dialog shows, when it
            // can't open at the folder (Geode's nfdwin.cpp): then without it.
            if (options.defaultPath && result.isErr() && result.unwrapErr() == "Unable to set default path to dialog") {
                options.defaultPath.reset();
                result = co_await gfile::pick(gfile::PickMode::OpenFile, std::move(options));
            }
            PickedSettings got;
            got.ready = true;
            if (result.isOk())
                got.path = gucci::stdPath(std::move(result).unwrap());
            else
                got.error = std::move(result).unwrapErr();
            geode::queueInMainThread([got = std::move(got)]() mutable {
                s_pickedSettings = std::move(got);
                s_settingsPicking = false;
            });
            co_return 0;
        }

        void pickSettingsFile() {
            if (s_settingsPicking)
                return;
            s_settingsPicking = true;
            // The handle is a temporary: dropping it detaches the task.
            (void)geode::async::runtime().spawn(pickSettingsTask());
        }

        // A file the picker brought back: read, then staged like a paste.
        void takePickedSettings() {
            if (!s_pickedSettings.ready)
                return;
            PickedSettings got = std::move(s_pickedSettings);
            s_pickedSettings = PickedSettings{};
            if (!got.error.empty()) {
#if defined(GEODE_IS_ANDROID)
                // Geode's launcher sends this same "Permission error" when the
                // picker is cancelled, when the file has no real path, and when
                // all-files access is refused (band_files.cpp's note).
                g_ioNote = fmt::format("No file came back from the picker ({}). If you chose one, Android didn't let "
                                       "the mod open it: open the file in another app, copy all of its text, and "
                                       "press Paste settings.",
                                       got.error);
#else
                g_ioNote = fmt::format("The file picker failed: {}. Paste settings reads the same text from the "
                                       "clipboard.",
                                       got.error);
#endif
                g_ioTone = Tone::Bad;
                return;
            }
            if (!got.path)
                return;  // cancelled
            std::string const name = gucci::pathToString(got.path->filename());
            std::error_code ec;
            auto const size = fs::file_size(*got.path, ec);
            if (ec) {
                g_ioNote = fmt::format("Couldn't open {}.", name);
                g_ioTone = Tone::Bad;
                return;
            }
            if (size > (1u << 20)) {
                g_ioNote = fmt::format("{} is far bigger than a Calculate settings file, so it isn't one.", name);
                g_ioTone = Tone::Bad;
                return;
            }
            std::ifstream f(*got.path, std::ios::binary);
            if (!f.is_open()) {
                g_ioNote = fmt::format("Couldn't open {}.", name);
                g_ioTone = Tone::Bad;
                return;
            }
            std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            stageImport(std::move(text), name);
        }

        void importExportCard() {
            auto& fw = analyzer();
            // Not in the search's hidden pass over the page, which would open
            // the confirm where it can't be seen.
            if (!search::indexing())
                takePickedSettings();
            kit::BeginCard("Import and export", "This page's settings, bands included, as text to share in Discord "
                                                "or keep in a file. Advanced's speed and debug settings stay on this "
                                                "device.");
            if (kit::Button("Copy settings")) {
                int count = 0;
                bool const ok = geode::utils::clipboard::write(fwstore::exportText(matjson::NO_INDENTATION, &count));
                g_ioNote = ok ? fmt::format("Copied {} settings, bands included.", count)
                              : std::string("Couldn't write to the clipboard.");
                g_ioTone = ok ? Tone::Muted : Tone::Bad;
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(fw.running());
            if (kit::Button("Paste settings"))
                stageImport(geode::utils::clipboard::read(), "");
            ImGui::EndDisabled();

            if (kit::Button("Export to file"))
                exportToFile();
            ImGui::SameLine();
            ImGui::BeginDisabled(fw.running() || s_settingsPicking);
            if (kit::Button(s_settingsPicking ? "Choosing..." : "Import from file"))
                pickSettingsFile();
            ImGui::EndDisabled();
#if defined(GEODE_IS_DESKTOP)
            ImGui::SameLine();
            if (kit::Button("Open folder")) {
                std::error_code ec;
                fs::create_directories(settingsFolder(), ec);
                (void)gfile::openFolder(settingsFolder());
            }
#endif
            if (fw.running())
                kit::Hint("Paste and Import wait for the run to finish.");
            kit::Hint("Paste and Import say how many settings change and ask first. Discord can send text this long "
                      "as a file (message.txt): Import from file reads that too. Your own sound and picture files "
                      "stay out of it: share those as a sound pack, under Bands.");
            if (!g_ioNote.empty())
                kit::Note(g_ioNote.c_str(), g_ioTone);
            kit::EndCard();
        }

        void advancedCard() {
            auto& s = S();
            kit::BeginCard("Advanced", "Run speed, what the screen does during a run, and debugging.");
            if (kit::FeatureBegin("Show advanced settings", nullptr, &g_showAdvanced)) {
                kit::Section("While it runs");
                if (feature("Analysis visuals", "Hide clutter on screen while the analyzer runs",
                            &FW::analysisVisuals)) {
                    flag("Lock camera",
                         "Keep the camera on the input being measured instead of jumping on every restore",
                         &FW::lockCamera);
                    flag("Hide spawn effects", "The respawn flash and circle, which would otherwise play on every test",
                         &FW::hideSpawnEffects);
                    kit::FeatureEnd();
                }
                // GucciBot (2026-10-23): anticroom's Leg Trail (antics-counter beta.5 and beta.6).
                flag("Leg trail",
                     "Draw each test in the level as it plays: yellow while it runs, green when it makes it, red "
                     "with an X where it dies. The thin white line is the macro's own run",
                     &FW::legTrail);

                kit::Section("Speed");
                if (feature("Turbo",
                            "Give the analyzer a large part of every frame. The game drops to a few FPS while "
                            "counting, but finishes several times faster",
                            &FW::turbo)) {
                    slider("Turbo budget", "Milliseconds spent analyzing per frame", &FW::turboBudgetMs, "%d ms");
                    kit::FeatureEnd();
                }
                if (feature("Adaptive budget",
                            "Spend a share of each frame instead of a fixed amount, so levels that already run "
                            "slowly count faster",
                            &FW::adaptiveBudget)) {
                    slider("Budget share", "How much of the time since the last frame to spend analyzing",
                           &FW::budgetSharePercent, "%d%%");
                    slider("Max budget", "Cap, so a long stall can't turn into one long freeze", &FW::maxBudgetMs,
                           "%d ms");
                    kit::FeatureEnd();
                }
                slider("Frame budget",
                       s.adaptiveBudget ? "The least the adaptive budget spends per frame"
                                        : "Milliseconds per frame spent analyzing. Higher finishes sooner but is "
                                          "choppier",
                       &FW::budgetMs, "%d ms");
                slider("Tick batch",
                       "Physics ticks run per game update while analyzing. The ticks are the same; this only skips "
                       "the scheduler and effects between them",
                       &FW::stepBatch, "%d");
                slider("Time cap",
                       "Stops a run that goes on longer than this and keeps what it measured. 0 has no cap",
                       &FW::timeCapMinutes, s.timeCapMinutes == 0 ? "no cap" : "%d min");

                // GucciBot (2026-10-23): from anticroom's antics-counter beta.7 changelog, experimental there too.
                kit::Section("Experimental");
                bool const running = analyzer().running();
                if (running)
                    kit::Hint(kRunWaits);
                ImGui::BeginDisabled(running);
                flag("Check past next input",
                     "Each test runs on to just before the input after the next one, so a death this shift causes "
                     "after the next input isn't missed. Stricter and slower: a death the next input's own timing "
                     "causes counts against this one too",
                     &FW::checkPastNextInput);
                // GucciBot (2026-10-23): from anticroom's antics-counter beta.4 and beta.6 changelogs.
                // GucciBot (2026-11-16): from Antic's Counter 1.0.0-beta.17's changelog and Nigel's 647 run.
                flag("Mid-tick edges stay sub-tick",
                     "A sub-tick count that comes to a whole number of frames, like 3.01, keeps its sub-tick "
                     "window when its edges fall inside a frame (-0.41 to +2.59) instead of showing the "
                     "whole-frame window. Only a count whose edges sit on frame edges shows the whole window then. "
                     "Off is the old count",
                     &FW::subtickOffTickEdges);
                flag("Steered sub-tick windows",
                     "When Ship Steering's whole-frame window is wider than a ship input's sub-tick count, the "
                     "input shows both together: on each side, whichever edge reaches further (for example -0.94 "
                     "from the sub-tick count and +3 from steering, 3.95). Off shows the wider of the two, as before",
                     &FW::steerSubtickMerge);
                flag("2-player fixes",
                     "For 2-player macros and dual levels. In a 2-player level a test moves only the measured "
                     "player's clicks, plays the other player's at their own timing with none skipped, and runs on "
                     "to the measured player's next click; in a 1-player level a click a macro stores for both "
                     "players counts once. Their windows can come out wider or narrower: wider where tests skipped "
                     "or moved the other player's clicks, narrower where a test now runs further and meets a later "
                     "death. On by default; off is the old count",
                     &FW::twoPlayerFixes);
                ImGui::EndDisabled();

                kit::Section("Debug");
                if (feature("Verbose log",
                            "Log every sample, checkpoint and tested shift to guccibot_fw.log",
                            &FW::verbose)) {
                    flag("Analysis overlay",
                         "Bottom left while counting: stage, current input, shift being tested, window so far, test "
                         "rate and elapsed time",
                         &FW::analysisOverlay);
                    flag("Player state diff",
                         "Compare the player's raw memory before and after each restore and log what changed. Slow; "
                         "for finding state checkpoints don't restore",
                         &FW::statePlayerDiff);
                    kit::FeatureEnd();
                }

                kit::Gap();
                ImGui::BeginDisabled(running);
                if (kit::Button("Reset all Calculate settings", Tone::Bad))
                    g_askReset = true;
                ImGui::EndDisabled();
                if (running)
                    kit::Hint("Reset waits for the run to finish.");
                kit::FeatureEnd();
            }
            kit::EndCard();
        }

        void confirms() {
            if (g_askClear) {
                kit::OpenConfirm(kClearId);
                g_askClear = false;
            }
            if (kit::Confirm(kClearId, "Clear the windows?",
                             "Every window for this macro goes, typed ones included, along with its text in the "
                             "level, here and in the copy saved next to the macro file. This can't be undone.",
                             "Clear") == 1) {
                auto& fw = analyzer();
                if (!fw.running()) {
                    fw.clear();
                    fw.clearDisplay();
                    GucciEngine::get()->saveAcFrameWindowResults();
                    GucciEngine::get()->fwAcReport.clear();
                    lstar::Solver::get()->markDirty();
                }
            }

            if (g_askDeletePage) {
                kit::OpenConfirm(kDeletePageId);
                g_askDeletePage = false;
            }
            // GucciBot (2026-10-23): the count is what Delete would take now,
            // by eraseMarks' own rule (one window an input; none once another
            // macro is loaded), so it is the number that goes. It can be fewer
            // than the rows: two rows can show one shared window.
            bool const sameMacro = GucciEngine::get()->replayName == g_pageToDeleteMacro;
            size_t const deleting = sameMacro ? analyzer().countMarks(g_pageToDelete) : 0;
            std::string const deleteTitle = fmt::format("Delete {} window{}?", deleting, deleting == 1 ? "" : "s");
            if (int const answer = kit::Confirm(kDeletePageId, deleteTitle.c_str(), g_pageToDeleteText.c_str(), "Delete");
                answer != 0) {
                // Windows are results: kept with the macro, and L* moves. Not
                // if another macro was loaded while the confirm was up.
                if (answer == 1 && sameMacro && analyzer().eraseMarks(g_pageToDelete) > 0) {
                    GucciEngine::get()->saveAcFrameWindowResults();
                    lstar::Solver::get()->markDirty();
                }
                g_pageToDelete.clear();
            }

            if (g_askSetAll) {
                kit::OpenConfirm(kSetAllId);
                g_askSetAll = false;
            }
            {
                std::string const setAllTitle = fmt::format("Set every window to {:g} frame{}?", g_setAllPending,
                                                            g_setAllPending == 1.0 ? "" : "s");
                auto const count = [](size_t n, char const* what) {
                    return fmt::format("{} {}{}", n, what, n == 1 ? "" : "s");
                };
                std::string replacing;
                if (g_setAllMeasured > 0)
                    replacing = count(g_setAllMeasured, "window") + " Calculate measured";
                if (g_setAllReplacing > 0)
                    replacing += (replacing.empty() ? count(g_setAllReplacing, "window") : " and " +
                                  std::to_string(g_setAllReplacing)) + " you typed by hand";
                std::string setAllText = fmt::format(
                    "This replaces {}. Running Calculate again won't undo it: the new windows count as typed by "
                    "hand. Clear on a row puts Calculate's own count back.",
                    replacing);
                if (g_setAllLeftOut > 0)
                    setAllText += " " + setAllLeftOutText(g_setAllLeftOut, g_setAllRan);
                // Not if another macro was loaded or recorded while the
                // confirm was up.
                if (kit::Confirm(kSetAllId, setAllTitle.c_str(), setAllText.c_str(), "Set") == 1 &&
                    macroKey() == g_setAllMacro)
                    setEveryWindow(analyzer(), g_setAllPending, S().labelReleases);
            }
            if (g_setAllNow) {
                g_setAllNow = false;
                if (macroKey() == g_setAllMacro) {
                    setEveryWindow(analyzer(), g_setAllPending, S().labelReleases);
                    // Nothing to confirm, so the releases it left out are
                    // said under the button (setAllTakes).
                    if (g_setAllLeftOut > 0) {
                        g_setAllNote = setAllLeftOutText(g_setAllLeftOut, g_setAllRan);
                        g_setAllNoteMacro = macroKey();
                    }
                }
            }

            if (g_askReset) {
                kit::OpenConfirm(kResetId);
                g_askReset = false;
            }
            if (kit::Confirm(kResetId, "Reset Calculate settings?",
                             "Every setting on this page goes back to its default, bands included. Measured windows "
                             "are kept.",
                             "Reset") == 1 &&
                !analyzer().running()) {  // a run can have started behind the question
                fwstore::resetAll();
                // Default Look lives on GucciEngine, not in the analyzer's
                // settings.
                auto* gb = GucciEngine::get();
                gb->fwDefaultLook = gb->fwDefaultLookBells = false;
                Mod::get()->setSavedValue("fw_default_look", false);
                Mod::get()->setSavedValue("fw_default_look_bells", false);
                g_openBands.clear();
                g_look = true;
            }

            // Paste settings and Import from file (importExportCard), with
            // the count worked out when the text was read.
            if (g_askImport) {
                kit::OpenConfirm(kImportId);
                g_askImport = false;
            }
            if (int const answer =
                    kit::Confirm(kImportId, g_importTitle.c_str(), g_importMessage.c_str(), "Change them");
                answer != 0) {
                if (answer == 1 && analyzer().running()) {
                    // The analyzer reads the settings while it runs.
                    importNote("Nothing changed: Calculate is running.", Tone::Warn);
                } else if (answer == 1) {
                    // Worked out again from the text: the settings as they
                    // are at the press.
                    auto const plan = fwstore::planImport(g_importText);
                    if (plan.error == fwstore::ImportError::None) {
                        fwstore::applyImport(plan);
                        if (plan.bandsChanged)
                            g_openBands.clear();
                        g_look = true;
                        importNote(fmt::format("{}: {} changed{}.{}",
                                               g_importFrom.empty() ? std::string("Pasted")
                                                                    : "Imported " + g_importFrom,
                                               plural(plan.changed, "setting", "settings"),
                                               plan.bandsChanged ? ", the bands among them" : "", skippedText(plan)),
                                   Tone::Good);
                    }
                }
                g_importText.clear();
            }

            // The Default Look offer (kLookOfferId), once nothing is being
            // typed into, dragged or picked from: it never takes a half-typed
            // number, a slider or a color picker from under the player. Not
            // in the search's hidden pass over the page, which would open it
            // where it can't be seen.
            if (g_lookOfferWanted && !search::indexing() && !ImGui::IsAnyItemActive() &&
                !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
                g_lookOfferWanted = false;
                if (GucciEngine::get()->fwDefaultLook && !g_lookOffered) {
                    g_lookOffered = true;
                    kit::OpenConfirm(kLookOfferId);
                }
            }
            if (kit::Confirm(kLookOfferId, "Turn off Default Look?",
                             "Default Look is on, so the markers and the corner count use NaN GD's colors and legend, "
                             "not your bands. Turn it off to see your bands there. Overlay > Default Look turns it "
                             "back on.",
                             "Turn it off", Tone::Accent, "Keep it on") == 1) {
                // As the Overlay card's switch does.
                auto* gb = GucciEngine::get();
                gb->fwDefaultLook = false;
                Mod::get()->setSavedValue("fw_default_look", false);
                g_look = true;
            }
        }

        // What a frame's changes need, once all its rows are drawn.
        void applyChanges() {
            if (g_changed)
                fwstore::save();
            // Redraw from here with the new look. Never mid-run: the analyzer
            // owns the screen then, and everything is redrawn when it finishes.
            auto& fw = analyzer();
            if (g_look && !fw.running())
                fw.clearDisplay();
            if (g_lstar)
                lstar::Solver::get()->markDirty();
        }

    } // namespace

    void calculate() {
#if GB_GEODE6 && defined(GEODE_IS_WINDOWS)
        kit::Note("Calculate is new on GD 2.2091: it has been checked mostly on GD 2.2081 so far. If its windows look "
                  "wrong here, please report it.",
                  Tone::Warn);
#elif !GB_NATIVE_ENGINE
        kit::Note("Calculate is untested on this platform: it has only been checked on Windows so far. If its windows look "
                  "wrong here, please report it.",
                  Tone::Warn);
#endif
        g_changed = g_look = g_lstar = false;

        runCard();
        frameWindowQueueCard();
        byHandCard();
        presetsCard();
        measurementCard();
        cbfCard();
        overlayCard();
        bandsCard();
        precisionCard();
        visualCard();
        importExportCard();
        advancedCard();
        confirms();
        applyChanges();
    }

    // Start a run, see it through, and the three switches worth changing
    // without leaving the level. The page's note about this platform isn't
    // repeated here: the first tab's Calculate button hasn't had it either.
    void calculateCompact() {
        g_changed = g_look = g_lstar = false;
        runRows(true);
        showWindowsRow(false);
        flag("Play sounds", nullptr, &FW::playSounds);
        // GucciBot (2026-12-22): read as each click is counted. Changed during
        // a run, it gave the clicks before one kind of window and the clicks
        // after the other. (The two switches above don't count anything.)
        bool const runs = analyzer().running();
        ImGui::BeginDisabled(runs);
        flag("Sub-tick (CBF)", nullptr, &FW::subframeProbe);
        ImGui::EndDisabled();
        if (runs)
            kit::Hint("Not while Calculate runs.");
        applyChanges();
    }

} // namespace gucci::ui::pages
