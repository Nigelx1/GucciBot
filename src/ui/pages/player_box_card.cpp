// The Player hitbox card on the Hacks page (hacks/player_box.hpp).

#include "ui/pages.hpp"
#include "ui/kit.hpp"

#include "core/GucciBot.hpp"
#include "hacks/player_box.hpp"
#include "legacy/game.hpp"

#include <Geode/Geode.hpp>
#include <imgui.h>

#include <algorithm>
#include <string>

using namespace geode::prelude;

namespace gucci::ui::pages {

    std::string boxText(gb::PlayerBox const& box) {
        std::string text = box.sized() ? fmt::format("{:g} x {:g}", box.x, box.y) : std::string("normal size");
        if (box.held)
            text += fmt::format(", held at {:g}", box.height);
        return text;
    }

    namespace {

        // Recording: a change is in the macro from its tick on, and starting
        // over goes back to how the run began, as with the tick rate.
        void recordedNote() {
            auto* gb = GucciEngine::get();
            if (!gb->isRecording())
                return;
            auto const& actions = gb->replay.m_actionAtom.m_actions;
            auto const changes = std::count_if(actions.begin(), actions.end(), [](gb::Action const& a) {
                return a.m_type == gb::ActionType::Player && !a.m_player2;
            });
            if (changes == 0)
                return;
            auto const now = playerbox::now(false), began = playerbox::began();
            if (playerbox::keepsNow()) {
                kit::Note(fmt::format("The next recording starts with this: {}.", boxText(now)).c_str());
                return;
            }
            std::string note = fmt::format("What you change is in the macro from here on ({} so far).",
                                           changes == 1 ? "1 change" : fmt::format("{} changes", changes));
            if (now == began) {
                kit::Note(note.c_str());
                return;
            }
            kit::Note((note + fmt::format(" If you start over, it goes back to: {}.", boxText(began))).c_str());
            if (kit::Button("Keep this when I start over"))
                playerbox::keepNow();
        }

    } // namespace

    void playerBoxCard() {
        kit::BeginCard("Player hitbox",
                       "Change it whenever you want. While you record, each change goes into the macro on the tick you "
                       "make it, and playback makes it there too.");
        bool const waits = playerbox::macroDecides();
        if (waits)
            kit::Note(fmt::format("The macro decides this while it plays. Right now: {}.",
                                  boxText(playerbox::now(false)))
                          .c_str());
        else if (legacy::on())
            kit::Note("Not with the 2.1 physics: turn them off first (the card below).");
        {
            kit::LegitGate gate;
            ImGui::BeginDisabled(waits || legacy::on());

            bool sized = playerbox::sizeOn();
            if (kit::SwitchRow("Change the hitbox size", "Blocks, spikes, orbs and portals all go by the new size",
                               &sized))
                playerbox::setSizeOn(sized);
            if (playerbox::sizeOn()) {
                // Counted once it's finished, so a half-typed number never
                // gets into a recording.
                float w = playerbox::width(), h = playerbox::height();
                kit::RowBegin("Width", "1 is the normal size. 0.01 to 5");
                if (kit::InputFloatCommit("boxwidth", &w, 0.1f, "%.3g"))
                    playerbox::setSize(w, playerbox::height());
                kit::RowEnd();
                kit::RowBegin("Height", nullptr);
                if (kit::InputFloatCommit("boxheight", &h, 0.1f, "%.3g"))
                    playerbox::setSize(playerbox::width(), h);
                kit::RowEnd();
            }

            bool const inLevel = GJBaseGameLayer::get() != nullptr;
            bool held = playerbox::holdOn();
            ImGui::BeginDisabled(!inLevel);
            if (kit::SwitchRow("Hold the icon at one height",
                               inLevel ? "Nothing moves it up or down. It starts at the height it's at now"
                                       : "Open a level first",
                               &held))
                playerbox::setHoldOn(held);
            ImGui::EndDisabled();
            if (playerbox::holdOn()) {
                bool const both = playerbox::bothHeld();
                float at = playerbox::heldAt();
                kit::RowBegin(both ? "First icon held at" : "Held at", "30 is one block");
                if (kit::InputFloatCommit("boxheld", &at, 1.f, "%.2f"))
                    playerbox::setHeldAt(at);
                kit::RowEnd();
                if (both) {
                    float at2 = playerbox::heldAt(true);
                    kit::RowBegin("Second icon held at", nullptr);
                    if (kit::InputFloatCommit("boxheld2", &at2, 1.f, "%.2f"))
                        playerbox::setHeldAt(at2, true);
                    kit::RowEnd();
                }
            }
            ImGui::EndDisabled();
        }
        recordedNote();
        kit::EndCard();
    }

} // namespace gucci::ui::pages
