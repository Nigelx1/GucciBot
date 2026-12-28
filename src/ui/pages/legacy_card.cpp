// The 2.1 physics card on the Hacks page (legacy/game.hpp).

#include "ui/pages.hpp"
#include "ui/kit.hpp"

#include "core/GucciBot.hpp"
#include "legacy/game.hpp"

#include <Geode/Geode.hpp>
#include <imgui.h>

using namespace geode::prelude;

namespace gucci::ui::pages {

    void legacyCard() {
        if (!legacy::possible())
            return;
        kit::BeginCard("2.1 physics",
                       "The icon moves the way it did in Geometry Dash 2.1: jumps, slopes, orbs, pads and portals. "
                       "A macro you record with this on turns it on by itself when it plays.");
        {
            kit::LegitGate gate;
            // A macro is made with one or the other from its first frame on.
            auto* gb = GucciEngine::get();
            // One made with them has turned them on as soon as it's loaded.
            bool const busy = (PlayLayer::get() && (gb->isRecording() || gb->isPlaying())) ||
                              (gb->isPlaying() && gb->replay.m_physics == legacy::kPhysics);
            ImGui::BeginDisabled(busy);
            bool on = legacy::on();
            if (kit::SwitchRow("Use the 2.1 physics",
                               busy ? "Not while a macro is recording or playing"
                                    : "240 TPS is 2.1 at 60 FPS: the old game moved 4 steps a frame",
                               &on))
                legacy::setOn(on);
            ImGui::EndDisabled();
        }
        if (legacy::on())
            kit::Hint("The path preview, the Pathfinder and the AI still go by the game's own physics. Not in platformer "
                      "levels or the editor.");
        else
            kit::Hint("For a macro from a bot for GD 2.1: Macro Tools > Edit a macro > Physics.");
        kit::EndCard();
    }

} // namespace gucci::ui::pages
