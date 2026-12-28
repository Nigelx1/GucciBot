// The 2.1 physics card on the Hacks page (legacy/game.hpp).

#include "ui/pages.hpp"
#include "ui/kit.hpp"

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
            bool on = legacy::on();
            if (kit::SwitchRow("Use the 2.1 physics",
                               "240 TPS is 2.1 at 60 FPS. For a macro made at another FPS, 4 times that many TPS", &on))
                legacy::setOn(on);
        }
        if (legacy::on())
            kit::Hint("The path preview, the Pathfinder and the AI still go by the game's own physics.");
        kit::EndCard();
    }

} // namespace gucci::ui::pages
