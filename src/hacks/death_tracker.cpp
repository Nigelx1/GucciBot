#include "hacks/death_tracker.hpp"

#include <Geode/Geode.hpp>
#include <Geode/loader/SettingV3.hpp>

using namespace geode::prelude;

namespace gucci::deathtracker {

    namespace {
        // Its "Safe Mode" setting, or null without the mod (or if a later
        // version of it has no such setting). Looked up once, at the first
        // call in a level, when every mod has loaded; never freed, so nothing
        // of another mod's is let go of while the game closes.
        BoolSettingV3* safeModeSetting() {
            static auto* const kept = [] {
                auto* found = new std::shared_ptr<BoolSettingV3>();
                if (auto* mod = Loader::get()->getLoadedMod("elohmrow.death_tracker")) {
                    *found = geode::cast::typeinfo_pointer_cast<BoolSettingV3>(mod->getSetting("safe-mode-v3"));
                    if (*found)
                        log::info("[DeathTracker] the bot's attempts are kept out of Death Tracker {}",
                                  mod->getVersion().toVString());
                    else
                        log::warn("[DeathTracker] Death Tracker {} has no safe mode setting: it may count the bot's "
                                  "attempts",
                                  mod->getVersion().toVString());
                }
                return found;
            }();
            return kept->get();
        }

        // load, not setValue: setValue has Geode write the setting to disk and
        // tells everybody it changed, on every call.
        void put(BoolSettingV3* setting, bool on) {
            (void)setting->load(matjson::Value(on));
        }
    } // namespace

    Hold::Hold(bool on) {
        if (!on)
            return;
        auto* setting = safeModeSetting();
        if (!setting || setting->getValue())
            return;  // not there, or the player has it on (it stays on)
        put(setting, true);
        m_held = true;
    }

    Hold::~Hold() {
        if (m_held)
            put(safeModeSetting(), false);
    }

} // namespace gucci::deathtracker
