// The "GD 2.209 safety" block in Settings > Diagnostics (GucciBot, 2026-12-22):
// what safe mode's GD 2.2091 half has done and whether it's all in
// (hacks/safemode_2209.hpp; the words are hacks/safety_report.hpp's). On a phone
// and on a Mac it is how those guards are tested, so it is plain lines that
// wrap, and one button copies all of it.

#include "hacks/safemode_2209.hpp"  // GB_SAFETY_2209

#if GB_SAFETY_2209

#include "hacks/safety_report.hpp"
#include "ui/kit.hpp"
#include "ui/pages.hpp"
#include "ui/ui.hpp"

#include <Geode/Geode.hpp>
#include <imgui.h>

#include <string>

namespace gucci::ui::pages {

    namespace {
        using safereport::Mark;

        Tone toneOf(Mark mark) {
            return mark == Mark::Bad ? Tone::Bad : mark == Mark::Wait ? Tone::Warn : Tone::Good;
        }

        void lines(safereport::Section const& s) {
            // Color for what needs a look, not for every line that's fine.
            for (auto const& l : s.lines)
                kit::Paragraph(branded(l.text).c_str(),
                               l.mark == Mark::Bad || l.mark == Mark::Wait ? toneOf(l.mark) : Tone::Plain);
        }
    }  // namespace

    void safetyBlock() {
        static std::string s_note;
        static double s_noteUntil = 0.0;
        static safereport::Report r;
        static double s_next = 0.0;

        // Read twice a second, not at every draw: what GD keeps about a level
        // can be long.
        if (double const now = ImGui::GetTime(); now >= s_next) {
            r = safemode::safetyReport();
            s_next = now + 0.5;
        }
        kit::Section("GD 2.209 safety");
        kit::Chip(r.verdict.c_str(), toneOf(r.mark));
        if (!r.why.empty())
            kit::Note(branded(r.why).c_str(), toneOf(r.mark));
        for (auto const& s : r.sections) {
            if (!s.details) {
                kit::Gap(0.3f);
                kit::Label(s.title.c_str(), Tone::Muted);
                lines(s);
            }
        }
        // Nothing of GD's records is read before this is pressed, where GD's
        // file hasn't been read yet (mayReadRecords, hacks/safemode_2209.cpp).
        if (!safemode::recordsWatched() && kit::Button("Check this level's records")) {
            safemode::watchRecords();
            s_next = 0.0;
        }
        kit::Gap(0.3f);
        for (size_t i = 0; i < r.sections.size(); ++i) {
            auto const& s = r.sections[i];
            // The title has numbers in it, so the id is the section's place.
            if (s.details && ImGui::TreeNode(reinterpret_cast<void const*>(i + 1), "%s", s.title.c_str())) {
                lines(s);
                ImGui::TreePop();
            }
        }
        if (kit::Button("Copy all of this")) {
            r = safemode::safetyReport();
            s_note = geode::utils::clipboard::write(branded(safereport::plainText(r)))
                         ? "Copied: paste it into a message."
                         : "Couldn't write to the clipboard.";
            s_noteUntil = ImGui::GetTime() + 4.0;
        }
        if (ImGui::GetTime() < s_noteUntil)
            kit::Hint(s_note.c_str());
        kit::Hint(branded(r.about).c_str());
    }

}  // namespace gucci::ui::pages

#endif  // GB_SAFETY_2209
