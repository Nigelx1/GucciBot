// The Click sounds page, written from scratch on 2026-10-02/03 (the earlier
// one went out with the ToastyReplay-derived code) and built from the kit
// alone. The sounds themselves are audio/clicks.*.

#include "ui/pages.hpp"
#include "core/geode_compat.hpp" // openFolder on Geode 6, stdPath

#include "audio/clicks.hpp"
#include "ui/kit.hpp"
#include "ui/search.hpp"

#include <Geode/Geode.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace gucci::ui::pages {

    namespace {

        std::string counted(int n, char const* what) {
            return fmt::format("{} {}{}", n, what, n == 1 ? "" : "s");
        }

        // A pack picker row. A chosen pack that has gone stays in the list,
        // marked, so the dropdown still says what is chosen.
        bool packRow(char const* label, char const* id, std::string* pack) {
            auto const& names = clicks::packNames();
            int index = -1;
            for (size_t i = 0; i < names.size(); ++i) {
                if (names[i] == *pack) {
                    index = static_cast<int>(i);
                    break;
                }
            }
            bool changed = false;
            kit::RowBegin(label, nullptr);
            if (index >= 0) {
                changed = kit::Dropdown(id, &index, names);
            } else {
                std::vector<std::string> shown = names;
                shown.push_back(*pack + " (missing)");
                index = static_cast<int>(names.size());
                changed = kit::Dropdown(id, &index, shown) && index < static_cast<int>(names.size());
            }
            kit::RowEnd();
            if (changed)
                *pack = names[static_cast<size_t>(index)];
            return changed;
        }

        // What the chosen pack holds, under its picker.
        void packStatus(bool p2) {
            auto const st = clicks::status(p2);
            if (!st.audioReady) {
                kit::Note("The game's sound system is not up yet.", Tone::Warn);
                return;
            }
            if (st.missing) {
                std::string const text =
                    st.builtIn ? fmt::format("That pack is gone, so {} plays instead. Put it back in the "
                                             "clickpacks folder and press Refresh.",
                                             st.name)
                               : std::string("That pack is gone, and there is no built-in pack to stand in.");
                kit::Note(text.c_str(), Tone::Warn);
            }
            kit::Hint(fmt::format("{}{}, {}, {}, {}", st.builtIn ? "Built in  |  " : "",
                                  counted(st.clicks, "click"), counted(st.releases, "release"),
                                  counted(st.softClicks, "soft click"), counted(st.softReleases, "soft release"))
                          .c_str());
            if (st.hasNoise)
                kit::Hint("With a background noise track.");
            if (st.clicks + st.softClicks == 0)
                kit::Note("This pack has no click sounds, so presses stay silent.", Tone::Warn);
            if (st.unreadable > 0)
                kit::Note(fmt::format("{} could not be opened; the Geode log says which.",
                                      counted(st.unreadable, "sound file"))
                              .c_str(),
                          Tone::Warn);
        }

        // ------------------------------------------------------------ packs from a .zip
        //
        // Import a .zip, by the theme page's picker rules (pages/themes.cpp:
        // file::pick is awaited only in an arc coroutine; what it brings back
        // is taken at the page's next draw).

        struct PickedZip {
            bool ready = false;
            std::optional<std::filesystem::path> path;  // nullopt: the dialog was cancelled
            std::string error;
        };
        PickedZip s_pickedZip;
        bool s_zipPicking = false;
        // What the last import did, under the buttons.
        std::string s_zipNote;
        Tone s_zipTone = Tone::Muted;

        arc::Future<int> pickZipTask() {
            namespace gfile = geode::utils::file;
            gfile::FilePickOptions options;
            options.filters.push_back({"Click pack", {"*.zip"}});
            gfile::PickResult result = co_await gfile::pick(gfile::PickMode::OpenFile, std::move(options));
            PickedZip got;
            got.ready = true;
            if (result.isOk())
                got.path = gucci::stdPath(std::move(result).unwrap());
            else
                got.error = std::move(result).unwrapErr();
            geode::queueInMainThread([got = std::move(got)]() mutable {
                s_pickedZip = std::move(got);
                s_zipPicking = false;
            });
            co_return 0;
        }

        void say(clicks::Imported const& got, char const* where) {
            bool const ok = got.problem.empty();
            if (!s_zipNote.empty())
                s_zipNote += "\n";
            else
                s_zipTone = Tone::Good;
            if (!ok)
                s_zipTone = Tone::Bad;
            s_zipNote += ok ? fmt::format("Unpacked {}: {}. {}", got.file, counted(got.sounds, "sound"), where)
                            : fmt::format("{} {}.", got.file, got.problem);
            if (ok && got.leftOut > 0)
                s_zipNote += fmt::format(" {} elsewhere in the .zip {} left out.", counted(got.leftOut, "sound"),
                                         got.leftOut == 1 ? "was" : "were");
        }

        // A .zip the picker brought back: unpacked, and the chosen pack.
        bool takePickedZip() {
            if (!s_pickedZip.ready)
                return false;
            PickedZip const got = std::move(s_pickedZip);
            s_pickedZip = PickedZip{};
            s_zipNote.clear();
            if (!got.error.empty()) {
#if defined(GEODE_IS_ANDROID)
                // Android's picker says the same when it was only cancelled.
                s_zipNote = fmt::format("No file came back from the picker ({}). If you chose one, put it in the "
                                        "clickpacks folder and press Refresh.",
                                        got.error);
#else
                s_zipNote = fmt::format("The file picker failed: {}. You can put the .zip in the clickpacks folder "
                                        "and press Refresh.",
                                        got.error);
#endif
                s_zipTone = Tone::Bad;
                return false;
            }
            if (!got.path)
                return false;
            auto const done = clicks::importZip(*got.path);
            auto& s = clicks::settings();
            say(done, s.enabled ? "It's your pack now." : "It's your pack once Click sounds are on.");
            if (!done.problem.empty())
                return false;
            s.pack = done.name;
            if (s.enabled)
                clicks::playClick(false);  // hear it, as when it's picked from the list
            return true;
        }

        void lookAgain() {
            s_zipNote.clear();
            for (auto const& done : clicks::importDropped())
                say(done, "It's in the Pack list.");
            clicks::refresh();
        }

    } // namespace

    void clickSoundsImportFile(std::string const& path) {
        s_pickedZip = PickedZip{true, std::filesystem::path(std::u8string(path.begin(), path.end())), {}};
    }

    void clickSounds() {
        auto& s = clicks::settings();
        bool dirty = false;
        // Not in the search's hidden pass over the page: these write files.
        if (!search::indexing()) {
            // A .zip put in the folder before the game was started.
            static bool s_looked = false;
            if (!s_looked) {
                s_looked = true;
                for (auto const& done : clicks::importDropped())
                    say(done, "It's in the Pack list.");
            }
            dirty |= takePickedZip();
        }

        kit::BeginCard("Click sounds", "A click when jump is pressed, a release when it is let go.");
        // The Demonlist's allowed-mods sheet: "Click sounds are not acceptable
        // as a replacement for actual click audio" (Nigel, 2026-11-02).
        kit::Note("Lists like the Demonlist don't take these as click audio for a record. Record your real clicks "
                  "with a mic.",
                  Tone::Muted);
        bool flipped = false;
        if (kit::FeatureBegin("On", nullptr, &s.enabled, nullptr, &flipped)) {
            if (packRow("Pack", "pack", &s.pack)) {
                dirty = true;
                clicks::playClick(false);  // hear the new pack straight away
            }
            packStatus(false);
            kit::RowBegin("", nullptr);
            if (kit::Button("Test", Tone::Accent))
                clicks::playClick(false);
            kit::RowEnd();

            float percent = s.volume * 100.f;
            if (kit::SliderRow("Volume", nullptr, &percent, 0.f, 200.f, "%.0f%%")) {
                s.volume = percent / 100.f;
                dirty = true;
            }
            dirty |= kit::SliderRow("Soft clicks",
                                    "A press this soon after a release, or a release this soon after its "
                                    "press, plays a soft sound. 0 never does",
                                    &s.softMs, 0, 300, "%d ms");
            dirty |= kit::SwitchRow("During playback", "Click for a playing macro's inputs too",
                                    &s.duringPlayback);
            dirty |= kit::SwitchRow("In renders", "Click while rendering, so the clicks are in the video",
                                    &s.inRenders);
            dirty |= kit::SwitchRow("Background noise",
                                    "A pack's noise track (a sound with \"noise\" in its name, in the pack's own "
                                    "folder) plays on a loop under the clicks",
                                    &s.noise);
            if (s.noise) {
                float noisePercent = s.noiseVolume * 100.f;
                if (kit::SliderRow("Noise volume", nullptr, &noisePercent, 0.f, 200.f, "%.0f%%")) {
                    s.noiseVolume = noisePercent / 100.f;
                    dirty = true;
                }
            }
            dirty |= kit::SwitchRow("Separate pack for player 2", "For two-player levels", &s.separateP2);
            if (s.separateP2) {
                if (packRow("Player 2 pack", "p2pack", &s.p2Pack)) {
                    dirty = true;
                    clicks::playClick(true);
                }
                packStatus(true);
                kit::RowBegin("", nullptr);
                if (kit::Button("Test player 2", Tone::Accent))
                    clicks::playClick(true);
                kit::RowEnd();
            }
            kit::FeatureEnd();
        }
        dirty |= flipped;
        kit::EndCard();

        kit::BeginCard("Your own packs", "Import a pack's .zip, or put its folder or .zip in the clickpacks folder and "
                                         "press Refresh.");
        kit::Paragraph("A pack is a folder holding up to four folders of sounds: clicks, releases, softClicks "
                       "and softReleases (WAV, MP3, OGG, FLAC or AIFF). Only clicks is needed, and its sounds "
                       "can also sit loose in the pack's own folder. A pack with player1 and player2 folders "
                       "gives each player their own sounds. Packs made for other bots usually work as they are.");
        kit::RowBegin("", nullptr);
        ImGui::BeginDisabled(s_zipPicking);
        if (kit::Button(s_zipPicking ? "Choosing..." : "Import a .zip", Tone::Accent)) {
            s_zipPicking = true;
            // The handle is a temporary: dropping it detaches the task.
            (void)geode::async::runtime().spawn(pickZipTask());
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (kit::Button("Refresh"))
            lookAgain();
        kit::RowEnd();
        if (!s_zipNote.empty())
            kit::Note(s_zipNote.c_str(), s_zipTone);
        kit::RowBegin("", nullptr);
        if (kit::Button("Open the clickpacks folder"))
            geode::utils::file::openFolder(clicks::packsDir());
        kit::RowEnd();
        kit::EndCard();

        if (dirty)
            clicks::saveSettings();
    }

} // namespace gucci::ui::pages
