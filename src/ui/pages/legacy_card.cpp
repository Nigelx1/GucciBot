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
                               "At 240 TPS, 2.1 at 60 FPS. A 2.1 macro made at more FPS plays at 4 times as many TPS", &on))
                legacy::setOn(on);
        }
        kit::EndCard();
    }

} // namespace gucci::ui::pages
