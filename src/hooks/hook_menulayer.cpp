#include "core/setup_check.hpp"
#include "ui/opening_video.hpp"
#include "ui/ui.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/MenuLayer.hpp>

using namespace geode::prelude;

// The setup check's once-a-launch popup (core/setup_check.hpp), on the first
// main menu: by then every mod has loaded and placed its hooks.
class $modify(GB7MenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init())
            return false;
        // The opening video first, if it plays (ui/opening_video.hpp): the
        // popup waits until it's over.
        gucci::openingvideo::menuShown(this);
        gucci::openingvideo::whenOver([] {
            gucci::setupcheck::showLaunchPopupOnce();
            gucci::ui::startNote();
        });
        return true;
    }
};
