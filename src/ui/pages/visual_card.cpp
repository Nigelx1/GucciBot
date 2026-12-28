// The Total difficulty card (Calculate page): src/visual.

#include "analysis/ac/framewindow.hpp"
#include "analysis/ac/shim.hpp"
#include "core/GucciBot.hpp"
#include "ui/kit.hpp"
#include "ui/look.hpp"
#include "ui/pages.hpp"
#include "visual/counter.hpp"
#include "visual/meter.hpp"
#include "visual/overlay.hpp"
#include "visual/total.hpp"

#include <Geode/Geode.hpp>

#include <algorithm>

using namespace geode::prelude;

namespace gucci::ui::pages {

    namespace {

        // Where the level is hard, from start to end: timing in white, what's
        // hard to see in the accent on top of it.
        void wholeLevel(visual::Curve const& curve) {
            float const s = look().roomScale(), wide = ImGui::GetContentRegionAvail().x, tall = 56.f * s;
            ImVec2 const at = ImGui::GetCursorScreenPos();
            ImGui::Dummy({wide, tall});
            auto* d = ImGui::GetWindowDrawList();
            auto const& pal = look().pal;
            d->AddRectFilled(at, {at.x + wide, at.y + tall}, u32(withAlpha(pal.raised, 0.6f)), 6.f * s);
            float const x0 = at.x + 6.f * s, x1 = at.x + wide - 6.f * s, y1 = at.y + tall - 4.f * s, high = tall - 10.f * s;
            int const n = visual::Curve::kParts;
            for (int i = 0; i < n; ++i) {
                float const a = x0 + (x1 - x0) * i / n, b = x0 + (x1 - x0) * (i + 1) / n;
                float const low = y1 - high * curve.timingAt[i], top = low - high * curve.visualsAt[i];
                d->AddRectFilled({a, low}, {b, y1}, u32(withAlpha(pal.ink, 0.45f)));
                d->AddRectFilled({a, top}, {b, low}, u32(withAlpha(pal.accent, 0.9f)));
            }
            if (ImGui::IsItemHovered()) {
                float const part = std::clamp((ImGui::GetIO().MousePos.x - x0) / std::max(x1 - x0, 1.f), 0.f, 1.f);
                int const i = std::min(static_cast<int>(part * n), n - 1);
                ImGui::SetTooltip("%s", fmt::format("{:.1f}%: timing {:.0f}, visuals {:.0f} (100 is the hardest spot)",
                                                    part * 100.f, curve.timingAt[i] * 100.f, curve.visualsAt[i] * 100.f)
                                            .c_str());
            }
        }

    } // namespace

    void visualCard() {
        auto& counter = visual::Counter::get();
        auto& overlay = visual::Overlay::get();
        auto& meter = visual::Meter::get();
        kit::BeginCard("Total difficulty",
                       "Experimental: how hard a level is in all, its timings and how well you can see them coming. "
                       "Based on zXdasfsa2's visual difficulty. The numbers are GucciBot's own for now, and they will "
                       "change.");
        meter.add();
        bool changed = false;
        if (meter.playing()) {
            auto* pl = PlayLayer::get();
            float const done = pl ? std::clamp(pl->getCurrentPercent() / 100.f, 0.f, 1.f) : 0.f;
            kit::Progress(done, fmt::format("Looking at the level: {:.0f}%", done * 100.f).c_str());
            kit::Gap(0.25f);
            if (kit::Button("Cancel", Tone::Bad))
                meter.stop("Stopped.");
        } else if (meter.waiting()) {
            kit::Hint("Calculate goes first: the timings are half of it.");
        } else {
            if (auto const& level = meter.level(); level) {
                kit::RowBegin("This level", "How long a very good player would need to beat it, always the same player. "
                                            "After an hour on a level their clicks are off by 17 ms, after ten hours by "
                                            "10, after a hundred by 7. What can't be seen in time they click from memory, "
                                            "off by half as much again");
                ImGui::TextUnformatted(visual::inWords(level.hours).c_str());
                kit::RowEnd();
                if (level.hours >= visual::kNever)
                    kit::Hint("Nobody plays like this macro: its timing is a machine's.");
                else if (visual::model().version == visual::Model{}.version)
                    kit::Hint((visual::comparedTo(level.hours, visual::knownLevels()) + ".").c_str());
                if (level.hours < visual::kNever) {
                    bool const real = visual::model().version == visual::Model{}.version;
                    kit::Hint(fmt::format("About {} attempts{}. With everything in plain sight it would be {}.",
                                          visual::about(real ? level.hours * visual::kAttemptsAnHour : level.attempts),
                                          real ? ", going by what players report on the GD Demon Ladder" : "",
                                          visual::inWords(level.plain))
                                  .c_str());
                }
                wholeLevel(meter.curve());
                kit::Gap(0.25f);
                // (the copy's name: saveMiddlePath in ui/shell.cpp)
                if (GucciEngine::get()->replayName.find(" (middle)") == std::string::npos)
                    kit::Hint("It goes by this macro, so a click it makes near the edge of its window makes the level "
                              "look harder. Middle path, further up, makes a copy without that: measure the copy for a "
                              "fairer number.");
            }
            std::string const no = meter.missing();
            ImGui::BeginDisabled(!no.empty());
            if (kit::Button(meter.level() ? "Measure again" : "Measure this level", Tone::Accent))
                meter.start();
            ImGui::EndDisabled();
            if (!no.empty())
                kit::Hint(no.c_str());
            else if (meter.adding())
                kit::Hint("Adding it up...");
            else if (!meter.level())
                kit::Hint("Plays the macro through once, faster and without sound, and looks at what each click would "
                          "hit if it came too early or too late. Calculate goes first, with its usual settings, if it "
                          "hasn't counted every click that way yet.");
            if (!meter.says().empty() && (meter.stopped() || !meter.level()) && meter.says() != no)
                kit::Note(meter.says().c_str(), meter.stopped() ? Tone::Warn : Tone::Muted);
            if (meter.level() && PlayLayer::get())
                if (auto const rp = ::Bot::get()->frameWindow().resumePoint(PlayLayer::get()); rp.valid)
                    kit::Note(fmt::format("Clicks that aren't in it, because Calculate couldn't measure them: {}.", rp.left)
                                  .c_str(),
                              Tone::Warn);
        }
        kit::Section("In the level");
        changed |= kit::SwitchRow("Difficulty bar",
                                  "Colors along the progress bar once the level is measured: green where it's easy, red "
                                  "at its hardest",
                                  &overlay.bar);
        {
            kit::LegitGate gate;  // it shows spikes a player can't see
            ImGui::BeginDisabled(meter.playing());
            bool on = counter.on();
            if (kit::SwitchRow("Show visual difficulty",
                               "Marks everything you have to see: green is easy to see, red is hard. Hidden spikes are "
                               "marked too, so it counts as a cheat",
                               &on)) {
                counter.setOn(on);
                changed = true;
            }
            ImGui::EndDisabled();
        }
        int kind = overlay.outlines ? 0 : 1;
        char const* const kinds[] = {"Outlines", "Circles"};
        if (kit::ChoiceRow("Marks", nullptr, &kind, kinds, 2)) {
            overlay.outlines = kind == 0;
            changed = true;
        }
        changed |= kit::SwitchRow("Numbers", "The chance to see each thing in time, in percent", &overlay.numbers);
        changed |= kit::SwitchRow("Panel", "The number so far, the seconds around it, what makes it hard, and the whole "
                                           "level",
                                  &overlay.panel);
        if (changed)
            overlay.save();
        kit::EndCard();
    }

} // namespace gucci::ui::pages
