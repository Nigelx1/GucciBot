// The interface's shell: the window, its pages, the in-game overlay, saved
// settings, and the ImGui hook the whole mod draws from. Written from scratch
// on 2026-10-01 to replace the old menu (see ui.hpp).

#include "audio/clicks.hpp"
#include "tools/click_rules_saved.hpp"
#include "tools/json_parse.hpp"
#include "tools/macro_convert.hpp"
#include "tools/macro_names.hpp"
#include "tools/preset_files.hpp"
#include "tools/share_bundle.hpp"
#include "tools/side_files.hpp"
#include "tools/band_path.hpp"
#include "tools/utf8.hpp"
#include "core/platform.hpp"
#include "core/gd_version.hpp"
#include "core/setup_check.hpp"
#include "core/tick2209.hpp"
#include "hacks/keybinds.hpp"
#include "hacks/legit.hpp"
#include "hacks/safemode.hpp"
#include "hacks/safemode_2209.hpp"  // GB_SAFETY_2209
#include "ui/step_buttons.hpp"
#include "ui/opening_video.hpp"
#include "ui/ui.hpp"
#include "ui/brand.hpp"
#include "ui/cursor.hpp"
#include "ui/kit.hpp"
#include "ui/layout.hpp"
#include "ui/look.hpp"
#include "ui/menu_fit.hpp"
#include "ui/pages.hpp"
#include "ui/press.hpp"
#include "ui/probe.hpp"
#include "ui/right_click.hpp"
#include "ui/search.hpp"
#include "ui/switch_keys.hpp"
#include "ui/state.hpp"
#include "ui/themes.hpp"
#include "ui/touch.hpp"

#include "absense/glue.hpp"
#include "ai/job.hpp"
#include "ai/pilot.hpp"
#include "analysis/ac/framewindow.hpp"
#include "analysis/ac/shim.hpp"
#include "analysis/pathfinder.hpp"
#include "audio/bigbrrr.hpp"
#include "audio/gameaudiomute.hpp"
#include "audio/juice_song.hpp"
#include "core/GucciBot.hpp"
#include "core/bot_switch.hpp"
#include "core/discord_status.hpp"
#include "core/mcp_only.hpp"
#include "hacks/autoclicker.hpp"
#include "mcp/mcp_server.hpp"
#include "mcp/test_settings.hpp"
#include "render/intro.hpp"
#include "render/renderer.hpp"
#include "replay/scbf_input.hpp"
#include "trainers/videomode.hpp"
#include "trainers/click_indicators.hpp"
#include "tools/macro_check.hpp"
#include "visual/meter.hpp"
#include "tools/save_target.hpp"
#include "tools/selfcheck.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/PopupManager.hpp>
#include <imgui-cocos.hpp>

#include <algorithm>
#include <cerrno>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <cmath>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <sstream>
#include <system_error>
#include <Geode/utils/async.hpp>
#include "core/geode_compat.hpp" // sha256
#include <thread>
#include <cctype>

using namespace geode::prelude;

namespace gucci::ui {

    // ---------------------------------------------------------------- state

    namespace {
        bool g_open = false;
        bool g_compact = false;
        int g_compactTab = 0;  // the tab it shows, in kCompactTabs' order (drawCompact)
        int g_compactFrame = -10;  // the ImGui frame its window was last drawn in
        int compactTabNamed(std::string const& name);  // 0, Macro, when none has that name
        int g_page = 0;
        Keys g_keys;
        int* g_captureTarget = nullptr;
        int* g_justCaptured = nullptr;
        bool g_captureShown = false;
        keychord::Pick g_picked;  // the keys held down for g_captureTarget
        bool g_menuClosed = false;  // let go of the keyboard next frame (setOpen)
        // loadSettings has run, so themes::activeId() is the theme picked
        // (disguised() reads the saved choice until then).
        bool g_settingsLoaded = false;

        struct KeySlot {
            const char* saveKey;
            const char* label;
            int Keys::*field;
            const char* hint = nullptr;
            // Its switch, where the switch has another name than the hotkey
            // (nullptr: the same name, in any card).
            const char* card = nullptr;
            const char* row = nullptr;
        };
        constexpr const char* kCompactTabHint =
            "Only while Compact Mode's window shows. Can be a key with Shift held";
        // Saved names are the old menu's, so existing bindings carry over.
        const KeySlot kKeySlots[] = {
#if defined(GEODE_IS_WINDOWS)
            {"key_menu", "Open the menu", &Keys::onMenu, "Unbind it and it goes back to Left Alt"},
#else
            {"key_menu", "Open the menu", &Keys::onMenu},
#endif
            {"key_frame_advance", "Pause / frame advance", &Keys::onFrameAdvance},
            {"key_frame_step", "Step one frame", &Keys::onFrameStep},
            {"key_back_step", "Step back one frame", &Keys::onBackStep},
            {"key_replay_toggle", "Start / stop playback", &Keys::onReplayToggle},
            {"key_noclip", "Noclip", &Keys::onNoclip},
            {"key_safe_mode", "Safe mode", &Keys::onSafeMode},
            {"key_audio_pitch", "Audio pitch follows speed", &Keys::onAudioPitch},
            {"key_rng_lock", "RNG lock", &Keys::onRngLock},
            {"key_layout_mode", "Layout mode", &Keys::onLayoutMode},
            {"key_no_mirror", "No mirror effect", &Keys::onNoMirror},
            {"key_autoclicker", "Autoclicker", &Keys::onAutoclicker, nullptr, "Autoclicker", "On"},
            {"key_intentional_death", "Record an intentional death", &Keys::onIntentionalDeath},
            {"key_auto_flip", "Auto flip on death", &Keys::onAutoFlip},
            {"key_prevent_death", "Prevent death", &Keys::onPreventDeath},
            {"key_mirror_inputs", "Mirror inputs", &Keys::onMirrorInputs},
            {"key_compact_mode", "Compact mode", &Keys::onCompactMode},
            {"key_compact_next", "Next compact tab", &Keys::onCompactNext, kCompactTabHint},
            {"key_compact_prev", "Previous compact tab", &Keys::onCompactPrev, kCompactTabHint},
            {"key_trajectory", "Show Trajectory", &Keys::onTrajectory},
            {"key_hitboxes", "Hitboxes", &Keys::onHitboxes, nullptr, "Hitboxes", "Show hitboxes"},
            {"key_hitborders", "Hitborders", &Keys::onHitborders, nullptr, "Hitborders", "Show hitborders"},
        };

        // Engine switches the engine does not load itself (engine_core's
        // loader covers the rest); read here at startup, same keys as before.
        struct SavedSwitch {
            const char* key;
            bool GucciEngine::*field;
        };
        const SavedSwitch kUiLoadedSwitches[] = {
            {"hack_hide_attempts", &GucciEngine::hackHideAttempts},
            {"hack_hide_percentage", &GucciEngine::hackHidePercentage},
            {"hack_no_flash", &GucciEngine::hackNoSpikeFlash},
            {"hack_icon_hack", &GucciEngine::hackIconHack},
            {"hack_auto_retry", &GucciEngine::hackAutoRetry},
            {"hack_respawn_instant", &GucciEngine::hackRespawnInstant},
            {"hack_safe_mode", &GucciEngine::protectedMode},
            {"hack_force_platformer", &GucciEngine::hackForcePlatformer},
            {"hack_no_mirror_recording_only", &GucciEngine::noMirrorRecordingOnly},
            {"show_macro_path", &GucciEngine::showMacroPath},
            {"trainer_reveal", &GucciEngine::trainerRevealEnabled},
            {"hack_rng_lock", &GucciEngine::rngLocked},
        };

        // Float settings the menu loads, with the same keys it saves them under.
        struct SavedFloat {
            const char* key;
            float GucciEngine::*field;
        };
        const SavedFloat kUiLoadedFloats[] = {
            {"hack_auto_retry_delay", &GucciEngine::hackAutoRetryDelay},
            {"macro_path_marker_size", &GucciEngine::macroPathMarkerSize},
            {"macro_path_line_opacity", &GucciEngine::macroPathLineOpacity},
            {"trainer_reveal_ahead", &GucciEngine::trainerRevealBuffer},
        };

        // A float setting's row edit, saved under its key.
        void saveFloat(const char* key, float value) {
            Mod::get()->setSavedValue<double>(key, value);
        }

        // gucci_menu's test look (ui.hpp, setTestTheme): what it put on, so
        // saveSettings can tell it from the user's own choice.
        struct TestLook {
            bool theme = false;
            int themeId = 0;
            std::string themeCustom;
            bool effects = false;
            bool effectsOn = true;
        };
        TestLook g_test;

        // A test look ends where the user changes it - picking a theme,
        // flipping Animations - and theirs is saved from then on.
        void lapseTestLook() {
            if (g_test.theme &&
                (themes::activeId() != g_test.themeId || themes::activeCustomName() != g_test.themeCustom))
                g_test.theme = false;
            if (g_test.effects && look().effects != g_test.effectsOn)
                g_test.effects = false;
        }

        // The user's own theme, as saved. (Also what ends a test's theme.)
        void applySavedTheme() {
            auto* mod = Mod::get();
            int const themeId = static_cast<int>(mod->getSavedValue<int64_t>("active_theme", 0));
            std::string const custom = mod->getSavedValue<std::string>("active_custom_theme", "");
            if (themeId == kCustomThemeId && !custom.empty())
                themes::setActiveCustom(custom);
            else
                themes::setActive(themes::builtin(themeId) ? themeId : 0);
            g_test.theme = false;
        }

        // Settings > Look > Text size as saved. The fonts are loaded for it
        // (the ImGui setup, below) before loadSettings reads the rest.
        // GucciBot (2026-12-29): with nothing saved yet, by the screen. It was
        // the same number of pixels on every one, so tiny on a big one.
        float savedTextScale() {
            double usual = 1.0;
#if defined(GEODE_IS_WINDOWS)
            if (auto* view = CCDirector::sharedDirector()->getOpenGLView())
                usual = std::clamp(std::round(view->getFrameSize().height / 54.0) / 20.0, 1.0, 1.6);
#endif
            return static_cast<float>(Mod::get()->getSavedValue<double>("ui_text_scale", usual));
        }

        // Nothing but its key opens the menu on Windows (a Mac and phones have
        // the pause menu's button), and one stray right click on its row would
        // unbind it: it goes back to Left Alt instead.
        void keepMenuKey() {
#if defined(GEODE_IS_WINDOWS)
            if (g_keys.onMenu == 0)
                g_keys.onMenu = Keys{}.onMenu;
#endif
        }

        void loadSettings() {
            auto* mod = Mod::get();
            for (auto const& slot : kKeySlots)
                g_keys.*(slot.field) = static_cast<int>(mod->getSavedValue<int64_t>(slot.saveKey, g_keys.*(slot.field)));
            keepMenuKey();
            switchkeys::load();
            applySavedTheme();
            g_compact = mod->getSavedValue<bool>("ui_compact_mode", false);
            g_compactTab = compactTabNamed(mod->getSavedValue<std::string>("ui_compact_tab", "Macro"));
            look().textScale = savedTextScale();
            look().effects = mod->getSavedValue<bool>("ui_effects", true);
            look().accentCycle = mod->getSavedValue<bool>("theme_glow_cycle", false);
            look().menuOpacity = std::clamp(static_cast<float>(mod->getSavedValue<double>("ui_menu_opacity", 1.0)),
                                            Look::kMinMenuOpacity, 1.f);
            layout::load();
#if defined(GEODE_IS_MOBILE)
            look().menuScale = static_cast<float>(mod->getSavedValue<double>("ui_menu_scale", 1.0));
#endif
            auto* gb = GucciEngine::get();
            for (auto const& s : kUiLoadedSwitches)
                gb->*(s.field) = mod->getSavedValue<bool>(s.key, gb->*(s.field));
            // GucciBot 2.0.1 (Nigel, 2026-11-23): Macro path's "Only up to your
            // best" (trainer_reveal) goes off once for everyone. Its default is
            // off since 2.0.1, but every install that ran 2.0 holds 2.0's
            // default, true (getSavedValue saves the default of a missing key).
            // The first launch with this turns it off and saves
            // trainer_reveal_off_once, so it never runs again and a choice made
            // after it stays. Nothing else is touched.
            if (!mod->getSaveContainerConst().contains("trainer_reveal_off_once")) {
                gb->trainerRevealEnabled = false;
                mod->setSavedValue("trainer_reveal", false);
                mod->setSavedValue("trainer_reveal_off_once", true);
            }
            for (auto const& f : kUiLoadedFloats)
                gb->*(f.field) = static_cast<float>(mod->getSavedValue<double>(f.key, gb->*(f.field)));
            gb->rngSeedVal = static_cast<uint32_t>(mod->getSavedValue<int64_t>("hack_rng_seed", gb->rngSeedVal));
            auto* brrr = BigBrrrManager::get();
            brrr->shakeEnabled = mod->getSavedValue<bool>("brrr_shake", brrr->shakeEnabled);
            brrr->startAtDrop = mod->getSavedValue<bool>("brrr_start_at_drop", brrr->startAtDrop);
            brrr->flickerIntensity = std::clamp(
                static_cast<float>(mod->getSavedValue<double>("brrr_flicker", brrr->flickerIntensity)), 0.f, 1.f);
            g_settingsLoaded = true;
        }

        void saveEngineSwitch(const char* key, bool value) {
            Mod::get()->setSavedValue(key, value);
        }

        // GucciBot (2026-10-23): saved values reach the disk (saved.json) about
        // two seconds after the last change, and when the menu closes. Geode
        // writes saved.json only when GD saves (quitting the game normally),
        // so a crash, a killed game or a phone closing it in the background
        // lost every change since then (anticroom's antics-counter beta.6
        // changelog: "Fixed settings resetting every time you reopen the game
        // for some people"). Every saved value counts, whoever set it: they're
        // compared with what was last written twice a second, never every
        // frame, and the write waits until they stop changing, so a slider
        // being dragged is written once, after it stops.
        void writeSavedValues(bool now) {
            using Clock = std::chrono::steady_clock;
            static std::optional<matjson::Value> s_written;  // as last written (at first, as loaded)
            static matjson::Value s_seen;                     // as at the last look
            static Clock::time_point s_lastLook{}, s_changedAt{};
            auto const t = Clock::now();
            if (!now && t - s_lastLook < std::chrono::milliseconds(500))
                return;
            s_lastLook = t;
            // A test launch (tools/assist.py) never writes saved.json: several
            // can run at once, and each would put back its own copy of the
            // user's settings (hooks/test_save_guard.cpp stops the exit save).
            if (safemode::testLaunch())
                return;
            auto* mod = Mod::get();
            auto const& saved = mod->getSaveContainerConst();
            if (!s_written) {
                s_written = saved;
                s_seen = saved;
                return;
            }
            if (!(saved == s_seen)) {
                s_seen = saved;
                s_changedAt = t;
            }
            if (saved == *s_written || (!now && t - s_changedAt < std::chrono::seconds(2)))
                return;
            // A test's settings (gucci_test_set, mcp/test_settings.hpp) go to
            // the disk as the user's own values, and stay in effect here.
            bool const shielded = testset::shieldForWrite();
            if (auto res = mod->saveData(); !res)
                log::warn("[GucciBot] couldn't write the saved settings: {}", res.unwrapErr());
            if (shielded)
                testset::unshieldAfterWrite();
            s_written = saved;
        }
    } // namespace

    void saveSettings() {
        auto* mod = Mod::get();
        for (auto const& slot : kKeySlots)
            mod->setSavedValue<int64_t>(slot.saveKey, g_keys.*(slot.field));
        switchkeys::save();
        // A test's theme and Animations (gucci_menu) are never saved: the
        // user's own choice stays.
        lapseTestLook();
        if (!g_test.theme) {
            mod->setSavedValue<int64_t>("active_theme", themes::activeId());
            mod->setSavedValue("active_custom_theme", themes::activeCustomName());
        }
        mod->setSavedValue("ui_compact_mode", g_compact);
        mod->setSavedValue<double>("ui_text_scale", look().textScale);
        if (!g_test.effects)
            mod->setSavedValue("ui_effects", look().effects);
        mod->setSavedValue("theme_glow_cycle", look().accentCycle);
        mod->setSavedValue<double>("ui_menu_opacity", look().menuOpacity);
#if defined(GEODE_IS_MOBILE)
        mod->setSavedValue<double>("ui_menu_scale", look().menuScale);
#endif
    }

    bool isOpen() {
        return g_open;
    }

    void setOpen(bool open) {
        if (g_open && !open) {
            saveSettings();
            // GucciBot (2026-10-23): closing the menu lets go of the keyboard.
            // A hotkey button left on "Press a key..." stayed armed, so the
            // next key pressed in the level was bound to it (Space could
            // become the menu key); and whatever ImGui had active lets go too.
            // (anticroom's antics-counter beta.5 changelog: "Text boxes in the
            // menu staying selected after the menu closes".)
            detail::setCaptureTarget(nullptr);
            g_menuClosed = true;
            openingvideo::answered();
        }
        g_open = open;
    }

    void toggleOpen() {
        setOpen(!g_open);
    }

    bool compactMode() {
        return g_compact;
    }

    void setCompactMode(bool on) {
        g_compact = on;
        Mod::get()->setSavedValue("ui_compact_mode", on);
    }

    Keys& keys() {
        return g_keys;
    }

    bool capturingKey() {
        return g_captureTarget != nullptr;
    }

    bool feedKeyCapture(int keyCode, bool down) {
        if (!g_captureTarget)
            return false;
        int hotkey = 0;
        if (keyCode == static_cast<int>(enumKeyCodes::KEY_Escape)) {
            if (!down)
                return false;
        } else if (g_captureTarget == &g_keys.onCompactNext || g_captureTarget == &g_keys.onCompactPrev) {
            // Compact Mode's tab hotkeys can be a key with Shift held. Shift goes
            // down first, so their buttons go on waiting for the key.
            if (!down)
                return false;
            auto const got = keychord::captured(keyCode, shiftHeld());
            if (!got)
                return true;
            hotkey = *got;
        } else {
            bool const mine = down || g_picked.has(keyCode);
            auto const got = g_picked.on(keyCode, down);
            if (!got)
                return mine;
            hotkey = *got;
        }
        *g_captureTarget = hotkey;
        g_justCaptured = g_captureTarget;
        detail::setCaptureTarget(nullptr);
        saveSettings();
        return true;
    }

    bool severalKeysHotkey(int keyCode, keychord::Held const& held) {
        return std::ranges::any_of(kKeySlots, [&](KeySlot const& slot) {
            return keychord::completes(g_keys.*(slot.field), keyCode, held);
        }) || switchkeys::anyCompletes(keyCode, held);
    }

    int* switchkeys::fixedKey(std::string_view card, std::string_view row) {
        for (auto const& slot : kKeySlots)
            if (slot.row ? row == slot.row && card == slot.card : row == slot.label)
                return &(g_keys.*(slot.field));
        return nullptr;
    }

    bool ctrlHeld() {
        // The game keyboard's Ctrl (hacks/keybinds.hpp, ctrlDown), not ImGui's:
        // on Windows ImGui never sees Ctrl go down on Geode 5, and on Geode 6
        // its Ctrl sticks down after Ctrl is let go (imgui-cocos hands it the
        // modifiers of every key going up, and Geode counts Ctrl as held on
        // the Ctrl key's own release), so the next plain Z was an undo.
        if (keybinds::ctrlDown())
            return true;
#if !defined(GEODE_IS_WINDOWS)
        // Off Windows, as before (imgui-cocos's handling there is unread).
        if (ImGui::GetCurrentContext() && ImGui::GetIO().KeyCtrl)
            return true;
#endif
#if defined(GEODE_IS_MACOS)
        // Cmd+Z on a Mac. Not seen on one: whether cocos keeps Cmd apart
        // from Control there is unread, so either counts.
        if (auto* kb = CCKeyboardDispatcher::get(); kb && kb->getCommandKeyPressed())
            return true;
#endif
        return false;
    }

    bool shiftHeld() {
        if (keybinds::shiftDown())
            return true;
#if !defined(GEODE_IS_WINDOWS)
        if (ImGui::GetCurrentContext() && ImGui::GetIO().KeyShift)
            return true;
#endif
        return false;
    }

    std::string keyName(int k) {
        if (keychord::isTogether(k)) {
            std::string all;
            for (int i = 0; i < keychord::kMostKeys; ++i)
                if (int const one = keychord::keyAt(k, i))
                    all += (all.empty() ? "" : " + ") + keyName(one);
            return all;
        }
        if (keychord::hasShift(k))
            return "Shift+" + keyName(keychord::keyOf(k));
        if (k == 0)
            return "Unbound";
        if ((k >= '0' && k <= '9') || (k >= 'A' && k <= 'Z'))
            return std::string(1, static_cast<char>(k));
        if (k >= 0x70 && k <= 0x87)
            return "F" + std::to_string(k - 0x6F);
        if (k >= 0x60 && k <= 0x69)
            return "Numpad " + std::to_string(k - 0x60);
        switch (k) {
            case 0x08: return "Backspace";
            case 0x09: return "Tab";
            case 0x0D: return "Enter";
            case 0x10: return "Shift";
            case 0x11: return "Ctrl";
#if defined(GEODE_IS_MACOS)
            // Alt's name there; either side of the keyboard (hacks/keybinds.cpp).
            case 0x12:
            case 0xA4:
            case 0xA5: return "Option";
#else
            case 0x12: return "Alt";
            case 0xA4: return "Left Alt";
            case 0xA5: return "Right Alt";
#endif
            case 0x13: return "Pause";
            case 0x14: return "Caps Lock";
            case 0x1B: return "Escape";
            case 0x20: return "Space";
            case 0x21: return "Page Up";
            case 0x22: return "Page Down";
            case 0x23: return "End";
            case 0x24: return "Home";
            case 0x25: return "Left";
            case 0x26: return "Up";
            case 0x27: return "Right";
            case 0x28: return "Down";
            case 0x2D: return "Insert";
            case 0x2E: return "Delete";
            case 0x6A: return "Numpad *";
            case 0x6B: return "Numpad +";
            case 0x6D: return "Numpad -";
            case 0x6E: return "Numpad .";
            case 0x6F: return "Numpad /";
            case 0xA0: return "Left Shift";
            case 0xA1: return "Right Shift";
            case 0xA2: return "Left Ctrl";
            case 0xA3: return "Right Ctrl";
            case 0xBA: return ";";
            case 0xBB: return "=";
            case 0xBC: return ",";
            case 0xBD: return "-";
            case 0xBE: return ".";
            case 0xBF: return "/";
            case 0xC0: return "`";
            case 0xDB: return "[";
            case 0xDC: return "\\";
            case 0xDD: return "]";
            case 0xDE: return "'";
            default: break;
        }
        char buf[16];
        std::snprintf(buf, sizeof(buf), "Key %d", k);
        return buf;
    }

    // GucciBot (2026-12-25, Nigel's ask): "some sort of starter notification
    // that says to press left alt (or option on mac)", "a first and only first
    // time thing". With whatever key it's on.
    // GucciBot (2026-12-27): once no popup is up any more. The setup check's
    // (setup_check.cpp) has its button right where the message goes, and most
    // new players see one: GD's Auto-Checkpoints are on by default.
    static void startNoteOnceClear() {
        // Next frame: the main menu calls this while it's being made.
        Loader::get()->queueInMainThread([] {
            auto* scene = CCScene::get();
            if (!scene || PopupManager::get().hasPendingPopups() || scene->getChildByType<FLAlertLayer>(0)) {
                startNoteOnceClear();
                return;
            }
            Mod::get()->setSavedValue("start_message_shown", true);
            Mod::get()->setSavedValue("tour_waiting", true);  // drawTour
            // Now: a game closed from inside a level writes nothing.
            (void)Mod::get()->saveData();
            std::string text = "Pause a level and press the GucciBot button to open the menu";
#if !defined(GEODE_IS_MOBILE)
            // As saved: the settings load with ImGui, which can be later.
            int key = static_cast<int>(Mod::get()->getSavedValue<int64_t>("key_menu", Keys{}.onMenu));
#if defined(GEODE_IS_WINDOWS)
            if (key == 0)
                key = Keys{}.onMenu;  // keepMenuKey
#endif
            if (key != 0)
                text = fmt::format("Press {} to open GucciBot", keyName(key));
#endif
            text = branded(text);
            auto* logo = disguised() ? nullptr : brand::pauseSprite(19.f);
            auto* note = logo ? Notification::create(text, logo, 8.f) : Notification::create(text, NotificationIcon::Info, 8.f);
            if (note)
                note->show();
            log::info("[start message] {}", text);
        });
    }

    void startNote() {
        static bool s_waiting = false;
        if (s_waiting || Mod::get()->getSavedValue<bool>("start_message_shown", false) || !botswitch::on() ||
            standDownBot() || mcponly::launch())
            return;
        s_waiting = true;
        startNoteOnceClear();
    }

    int activeThemeId() {
        return themes::activeId();
    }

    bool disguised() {
        // The stand-down popup (GucciEngine::initialize) and the setup check's
        // launch popup can come before loadSettings, which runs at ImGui's
        // setup: until then the theme in use is still the default, and the
        // saved choice says what it will be. Picking a theme saves it at once
        // (pages/themes.cpp), so that is never stale. Read without a default,
        // which would write one: a missing key reads as 0, GucciBot.
        int const id = g_settingsLoaded ? themes::activeId()
                                        : static_cast<int>(Mod::get()->getSavedValue<int64_t>("active_theme"));
        return id == themes::kGBotTheme;
    }

    const char* brandName() {
        return disguised() ? "GBot" : "GucciBot";
    }

    std::string branded(std::string text) {
        if (!disguised())
            return text;
        constexpr std::string_view kName = "GucciBot";
        constexpr std::string_view kDisguise = "GBot";
        for (size_t at = text.find(kName); at != std::string::npos; at = text.find(kName, at + kDisguise.size()))
            text.replace(at, kName.size(), kDisguise);
        return text;
    }

    std::string macroExtension() {
        return themes::active().extension;
    }

    std::vector<std::string> knownMacroExtensions() {
        std::vector<std::string> out;
        auto add = [&](std::string const& ext) {
            if (!ext.empty() && std::find(out.begin(), out.end(), ext) == out.end())
                out.push_back(ext);
        };
        add(macroExtension());
        for (auto const& t : themes::builtins())
            add(t.extension);
        for (auto const& t : themes::customs())
            add(t.extension);
        return out;
    }

    std::string activeCustomThemeName() {
        return themes::activeId() == kCustomThemeId ? themes::activeCustomName() : std::string();
    }

    std::string activeCustomThemeExtension() {
        return themes::activeId() == kCustomThemeId ? themes::active().extension : std::string();
    }

    std::filesystem::path customThemesDir() {
        return themes::customThemesDir();
    }

    ThemeAudio activeThemeAudio() {
        return themes::audio(themes::active());
    }

    // Read every frame (themes::builtins), so kept here once read; saved the
    // moment it changes.
    static int g_explicitContent = -1;  // -1: not read yet
    bool explicitContent() {
        if (g_explicitContent < 0)
            g_explicitContent = Mod::get()->getSavedValue<bool>("explicit_content", false) ? 1 : 0;
        return g_explicitContent == 1;
    }

    void setExplicitContent(bool on) {
        g_explicitContent = on ? 1 : 0;
        Mod::get()->setSavedValue("explicit_content", on);
        // A drop that's playing starts over, so it picks its song again: off,
        // a theme's own song stops, and a track the user put in the BIG BRRRR
        // folder keeps playing (start() finds nothing else and switches off).
        auto* brrr = BigBrrrManager::get();
        if (brrr->enabled) {
            brrr->setEnabled(false);
            brrr->setEnabled(true);
        }
    }

    std::string setBrrrSongStart(double sec) {
        using Source = BigBrrrManager::Source;
        // To the millisecond, as FMOD seeks: the card's box is a float, and
        // 12.3 would otherwise be saved as 12.300000190734863.
        sec = std::isfinite(sec) ? std::round(std::clamp(sec, 0.0, BigBrrrManager::kMaxSongStart) * 1000.0) / 1000.0
                                 : 0.0;
        auto* brrr = BigBrrrManager::get();
        auto const song = brrr->pick();
        // The same time again (the box's - at 0, Enter with nothing typed):
        // nothing to save, and a playing song plays on.
        if (BigBrrrManager::ownSong(song.source) && std::abs(song.dropSec - sec) < 0.0005)
            return {};
        if (song.source == Source::Folder) {
            BigBrrrManager::setSongStart(gucci::pathToString(song.path.filename()), sec);
        } else if (song.source == Source::CustomTheme) {
            // The theme as saved, never the editor's live preview of a draft
            // (themes::active() while the editor is open). A copy: saveCustom
            // reloads the list, and nothing in it survives that.
            themes::Theme const* saved =
                themes::activeId() == kCustomThemeId ? themes::findCustom(themes::activeCustomName()) : nullptr;
            if (!saved || !saved->custom)
                return "No custom theme of yours is in use";
            themes::Theme theme = *saved;
            theme.dropOffsetSec = sec;
            std::string const name = theme.name;
            if (std::string why = themes::saveCustom(theme, name); !why.empty())
                return why;
        } else {
            return "The song that plays isn't one of yours: a theme's own song starts at its drop";
        }
        if (brrr->enabled && brrr->startAtDrop)
            brrr->setEnabled(true);  // a playing drop starts over at the new time
        return {};
    }

    namespace detail {
        int* captureTarget() {
            return g_captureTarget;
        }
        void setCaptureTarget(int* target) {
            g_captureTarget = target;
            g_captureShown = target != nullptr;
            g_picked.clear();
        }
        void captureShown() {
            g_captureShown = true;
        }
        // GucciBot (2026-12-27): a hotkey button left on "Press a key..." went
        // on waiting after a click elsewhere had closed its window, and the
        // next key pressed was bound to it: Left Alt, to close the menu.
        void captureFrameBegin() {
            if (g_captureTarget && !g_captureShown)
                setCaptureTarget(nullptr);
            g_captureShown = false;
        }
        int capturedSoFar() {
            return g_picked.soFar();
        }
        bool takeCaptured(int* target) {
            if (g_justCaptured != target)
                return false;
            g_justCaptured = nullptr;
            return true;
        }
    } // namespace detail

    // ---------------------------------------------------------------- pages

    namespace {

        bool engineSwitch(const char* label, const char* hint, bool* value, const char* saveKey) {
            bool const changed = kit::SwitchRow(label, hint, value);
            if (changed && saveKey)
                saveEngineSwitch(saveKey, *value);
            return changed;
        }

        // A switch for something safe mode counts as a cheat: greyed out and
        // held off while Legit only is on (hacks/legit.hpp).
        bool cheatSwitch(const char* label, const char* hint, bool* value, const char* saveKey) {
            kit::LegitGate gate;
            return engineSwitch(label, hint, value, saveKey);
        }

        std::filesystem::path replaysDir() {
            return gucci::stdPath(Mod::get()->getSaveDir()) / "replays";
        }

        // The extension a converted or copied-in macro gets, and the one
        // "Convert to" offers: the plain .brrr, or while disguised the theme's
        // own (GBot's .gbot), so nothing made then says Brrr.
        std::string plainMacroExtension() {
            return disguised() ? macroExtension() : std::string(".brrr");
        }

        void noteOldTpsImport(std::string const& name, std::filesystem::path const& file);

        // With an extension, that one file: one name may be saved under
        // several themes, and a Saved macros row names one of them.
        void loadMacroByName(std::string const& name, std::string const& only = "") {
            auto* gb = GucciEngine::get();
            std::error_code ec;
            for (auto const& ext : knownMacroExtensions()) {
                if (!only.empty() && ext != only)
                    continue;
                auto path = replaysDir() / pathFromUtf8(name + ext);
                if (std::filesystem::exists(path, ec)) {
                    gb->replay.load(path);
                    gb->replayName = name;
                    noteOldTpsImport(name, path);
                    return;
                }
            }
        }

        // The TPS changes in the macro in memory.
        size_t tpsChangesInMacro() {
            auto const& actions = GucciEngine::get()->replay.m_actionAtom.m_actions;
            return static_cast<size_t>(std::count_if(actions.begin(), actions.end(), [](gb::Action const& a) {
                return a.m_type == gb::ActionType::TPS;
            }));
        }

        // GucciBot (2026-12-27): the macro in memory is from another rate than
        // the game runs at: one was typed in since it was recorded or loaded. A
        // macro is ticks, so at another rate it's another run. (One with TPS
        // changes in it sets its own rate at every start.)
        bool macroAtOtherRate() {
            auto* gb = GucciEngine::get();
            return !gb->replay.m_actionAtom.empty() && !gb->isRecording() &&
                   std::abs(gb->updater.m_tps - gb->replay.m_initialTPS) > 0.01 && tpsChangesInMacro() == 0;
        }

        // The loaded macro to the replays folder, under its name and the
        // theme's extension: the Macro page's Save and Compact Mode's. With
        // "Back up a macro before overwriting it" on, the file it replaces is
        // backed up first (Compact Mode's Save skipped that).
        // What the last Save said (under the button that made it): a name
        // the file system can't take, a failed write, or that it saved.
        std::string g_saveNote;
        bool g_saveNoteOk = false;

        // The macro in memory written as replays/<name><theme's extension>,
        // the file there backed up first when that's on. The Name box takes
        // the name (Save as "X 2" changes it).
        void writeMacroAs(std::string const& name) {
            auto* gb = GucciEngine::get();
            gb->replayName = name;
            std::error_code ec;
            std::filesystem::create_directories(replaysDir(), ec);
            auto const path = replaysDir() / pathFromUtf8(name + macroExtension());
            if (gb->replayBackupsEnabled)
                gb->replay.backupExisting(path);
            bool const written = gb->replay.save(path);
            gb->reloadMacroList();
            g_saveNoteOk = written;
            // At another rate the macro still keeps its own (GucciReplaySystem::
            // save); one that's wrong in the file is changed in Macro Tools.
            g_saveNote = !written ? fmt::format("Couldn't save \"{}\": the file couldn't be written.", name)
                         : macroAtOtherRate()
                             ? fmt::format("Saved \"{}\" at {:g} TPS, its own rate. Macro Tools can change it.", name,
                                           gb->replay.m_initialTPS)
                             : fmt::format("Saved \"{}\".", name);
        }

        // GucciBot (2026-11-16), Nigel: "we gotta be able to append stuff, so
        // the most intuitive option that keeps both". A Save over the file the
        // macro came from (carried on recording from it, edited, saved again)
        // writes at once, as always. A Save over another macro's file (a fresh
        // recording with the old name still in the Name box, or a name typed
        // in that's taken) asks first: Replace, Save as "<name> 2", or Cancel
        // (saveQuestion, drawn under each Save button).
        std::string g_askName;   // the name asked about; empty: no question
        bool g_askOpen = false;  // open the popup the next time it's drawn

        std::string nextFreeMacroName(std::string const& name) {
            auto* gb = GucciEngine::get();
            return savetarget::nextFreeName(name, [gb](std::string const& n) { return !gb->findMacroFile(n).empty(); });
        }

        void showNotice(std::string const& text, NotificationIcon icon, float seconds);

        // GucciBot (2026-12-27): the middle path's run is over. A path it found
        // is a macro of its own: "<name> (middle)", beside the one it was made
        // from, which stays as it is. It's loaded and its windows are counted.
        void saveMiddlePath() {
            auto* gb = GucciEngine::get();
            auto& fw = ::Bot::get()->frameWindow();
            std::string text = fw.status();
            bool ok = fw.lastRunOk();
            auto const line = fw.takeMiddle();
            gb->saveAcResultsAfterRun(false);  // the macro's own windows, back as they were
            auto& actions = gb->replay.m_actionAtom.m_actions;
            if (ok && line.size() == actions.size()) {
                std::string const from = gb->replayName;
                std::string name = from + " (middle)";
                if (!gb->findMacroFile(name).empty())
                    name = nextFreeMacroName(name);
                auto const own = actions;
                for (size_t k = 0; k < actions.size(); k++)
                    actions[k].m_frame = line[k];
                // What's kept beside a macro is the other path's.
                gb->replay.m_pathSamples.clear();
                gb->fwMarks.clear();
                fw.clear();
                writeMacroAs(name);
                if (g_saveNoteOk) {
                    loadMacroByName(name, macroExtension());
                    text += fmt::format(" Saved as \"{}\". Counting its windows now.", name);
                    gb->analyzeFrameWindows();
                } else {
                    ok = false;
                    text = g_saveNote;
                    actions = own;
                    loadMacroByName(from);
                }
            }
            gb->fwAcReport = text;
            gb->fwAcOk = ok;
            showNotice("Calculate: " + text, ok ? NotificationIcon::Success : NotificationIcon::Warning, 6.f);
        }

        void saveLoadedMacro() {
            auto* gb = GucciEngine::get();
            g_saveNoteOk = false;
            // Rename's rule (engine_core.cpp moveMacro): a slash would put the
            // file outside the replays folder, the rest can't be in a name.
            if (gb->replayName.find_first_of("\\/:*?\"<>|") != std::string::npos) {
                g_saveNote = "Not saved: a name can't have any of \\ / : * ? \" < > |";
                return;
            }
            auto const path = replaysDir() / pathFromUtf8(gb->replayName + macroExtension());
            std::error_code ec;
            bool const exists = std::filesystem::exists(path, ec);
            auto const& from = gb->replay.m_savedFrom;
            bool const own = !from.empty() && std::filesystem::equivalent(path, from, ec);
            if (savetarget::decide(exists, own) == savetarget::Decision::Ask) {
                g_askName = gb->replayName;
                g_askOpen = true;
                g_saveNote.clear();
                return;
            }
            writeMacroAs(gb->replayName);
        }

        // The question a Save over another macro asks. Drawn right after each
        // Save button (the Macro page's, Compact Mode's), where it opens.
        void saveQuestion() {
            static constexpr char kId[] = "##savequestion";
            if (search::indexing())  // the search's hidden pass over every page
                return;
            if (g_askOpen && !g_askName.empty()) {
                ImGui::OpenPopup(kId);
                g_askOpen = false;
            }
            // Grown with the text past 1.40x Text size (Look::roomScale).
            float const width = std::min(380.f * look().roomScale(), ImGui::GetIO().DisplaySize.x - 32.f);
            ImGui::SetNextWindowSize(ImVec2(width, 0.f), ImGuiCond_Always);
            if (!ImGui::BeginPopupModal(kId, nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize))
                return;
            auto* gb = GucciEngine::get();
            std::string const name = g_askName;
            std::string const other = nextFreeMacroName(name);
            {
                UseFont f(Font::Strong);
                ImGui::TextWrapped("%s", fmt::format("There's already a macro called \"{}\".", name).c_str());
            }
            kit::Gap(0.3f);
            kit::Paragraph(fmt::format("Replace it with this one{}, or keep both and save this one as \"{}\".",
                                       gb->replayBackupsEnabled ? " (it's backed up first)" : "", other)
                               .c_str());
            kit::Gap(0.5f);
            float const full = kit::Avail();
            bool done = false;
            if (kit::Button(fmt::format("Save as \"{}\"", other).c_str(), Tone::Accent, full)) {
                writeMacroAs(other);
                done = true;
            }
            if (kit::Button("Replace", Tone::Bad, full)) {
                writeMacroAs(name);
                done = true;
            }
            if (kit::Button("Cancel", Tone::Plain, full))
                done = true;
            if (done) {
                g_askName.clear();
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        // Under a Save button: what it said, for a few seconds after it did.
        void saveNoteRow() {
            static std::string s_shown;
            static double s_since = 0.0;
            if (g_saveNote.empty())
                return;
            double const now = ImGui::GetTime();
            if (s_shown != g_saveNote || s_since > now) {
                s_shown = g_saveNote;
                s_since = now;
            }
            // A failure stays until the next Save; a success fades after 4 s.
            if (g_saveNoteOk && now - s_since > 4.0) {
                g_saveNote.clear();
                s_shown.clear();
                return;
            }
            kit::Note(g_saveNote.c_str(), g_saveNoteOk ? Tone::Good : Tone::Warn);
        }

        // GucciBot (2026-12-21): what a grayed Save is missing, or nullptr when
        // it can be pressed. A player found Save grayed after a run with no reason
        // anywhere: the recording was empty. Each fits on one line in Compact
        // Mode.
        char const* saveNeeds() {
            auto* gb = GucciEngine::get();
            bool const named = !gb->replayName.empty();
            if (gb->replay.m_actionAtom.empty())
                return named ? "Nothing recorded to save yet." : "Save needs a recording and a name.";
            return named ? nullptr : "Save needs a name. Type one above.";
        }

        // It, under each Save button, as text: a phone has no hover. While
        // recording the line keeps its place when there's nothing to say.
        // Otherwise the first click recorded would pull everything below it up
        // a line, and in Compact Mode that puts Full menu where the finger is
        // tapping > (the step buttons are right above it).
        void saveNeedsRow(char const* needs) {
            if (needs) {
                kit::Hint(needs);
            } else if (GucciEngine::get()->isRecording()) {
                UseFont f(Font::Small);
                ImGui::Dummy(ImVec2(0.f, ImGui::GetTextLineHeight()));
            }
        }

        // A Geode notification is one line of text, and Calculate's longer
        // ones ran off both sides of the screen (2026-11-01, 1850 px wide).
        // This one breaks into lines that fit 90% of the screen's width,
        // measured with the notification's own label, less the icon beside
        // it and the backdrop's edge (about 35 of its units).
        void showNotice(std::string const& text, NotificationIcon icon, float seconds) {
            auto* note = Notification::create(text, icon, seconds);
            if (!note)
                return;
            auto* label =
                geode::cocos::findFirstChildRecursive<CCLabelBMFont>(note, [](CCLabelBMFont*) { return true; });
            float const scale = label ? label->getScale() * note->getScale() : 0.f;
            if (scale > 0.f) {
                float const room = (CCDirector::get()->getWinSize().width * 0.9f - 35.f * note->getScale()) / scale;
                std::string wrapped;
                std::string line;
                std::istringstream words(text);
                for (std::string word; words >> word;) {
                    std::string const longer = line.empty() ? word : line + ' ' + word;
                    label->setString(longer.c_str());
                    if (!line.empty() && label->getContentSize().width > room) {
                        wrapped += line + '\n';
                        line = word;
                    } else {
                        line = longer;
                    }
                }
                note->setString(wrapped + line);
            }
            note->show();
        }

        // Calculate from the Macro page or Compact Mode. Why a run didn't
        // start is on the Calculate page, which may not be open: it's said
        // where you are too.
        void startCalculate() {
            auto* gb = GucciEngine::get();
            gb->analyzeFrameWindows();
            if (!gb->fwAcOk && !gb->fwAcReport.empty())
                showNotice("Calculate: " + gb->fwAcReport, NotificationIcon::Warning, 4.f);
        }

        std::string g_rowNote;  // what the last row action said, when it failed
        bool g_rowNoteOk = false;  // ...or what it did, when that's worth saying

        // The theme (built-in or custom) whose macros save with `ext`.
        themes::Theme const* themeForExtension(std::string const& ext) {
            for (auto const& t : themes::builtins())
                if (t.extension == ext)
                    return &t;
            for (auto const& t : themes::customs())
                if (t.extension == ext)
                    return &t;
            return nullptr;
        }

        // A saved macro's tag in the list: the theme it was saved under (by
        // its extension), unless that's the plain .brrr, or the extension
        // itself when no theme has it. None while disguised (GBot): the tags
        // name the themes. `theme` gets the tagged theme, when one has it.
        std::string macroTag(std::string const& ext, themes::Theme const** theme = nullptr) {
            bool const tagged = !disguised() && !ext.empty() && ext != ".brrr";
            themes::Theme const* t = tagged ? themeForExtension(ext) : nullptr;
            if (theme)
                *theme = t;
            return !tagged ? std::string() : t ? t->name : ext;
        }

        // A saved macro and its sidecars, gone. Empty on success, else why not.
        std::string deleteMacroFiles(std::string const& name, std::string const& ext = "") {
            auto* gb = GucciEngine::get();
            std::error_code ec;
            auto const file = gb->findMacroFile(name, ext);
            // GucciBot (2026-11-16): the macro in memory came from this file:
            // it no longer does. Save still brings it back (a free name is
            // written at once), but a macro that takes the name later is
            // another one, and Save asks before replacing it.
            bool const wasSource = !file.empty() && !gb->replay.m_savedFrom.empty() &&
                                   std::filesystem::equivalent(file, gb->replay.m_savedFrom, ec);
            ec.clear();
            if (file.empty() || !std::filesystem::remove(file, ec))
                return fmt::format("Couldn't delete \"{}\"{}", name, ec ? ": " + ec.message() : ".");
            for (auto const& side : sidefiles::of(file, knownMacroExtensions()))
                std::filesystem::remove(side.path, ec);
            if (wasSource)
                gb->replay.m_savedFrom.clear();
            gb->reloadMacroList();
            return "";
        }

        // ---- other bots' macros, in and out (tools/macro_convert)

        int g_convertShift = 0;  // a nudge, in frames, on top of each format's own

        // GucciBot (2026-10-23): a file that won't open says so in `error`
        // instead of reading as empty ("The file is empty."): Android's picker
        // can hand back a path GD isn't allowed to read.
        std::vector<uint8_t> readAll(std::filesystem::path const& p, std::string* error = nullptr) {
            std::ifstream f(p, std::ios::binary);
            if (!f) {
                int const why = errno;
                if (error)
                    *error = fmt::format("Couldn't open {}{}", gucci::pathToString(p.filename()),
                                         why ? ": " + std::generic_category().message(why) : std::string("."));
                return {};
            }
            return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        }

        // Where a macro goes when it can't be picked: the replays folder
        // needs no permission, and lists it with a Convert button. While
        // disguised the path isn't printed (it holds the mod's id,
        // nigelx1.guccibot): Open folder goes there.
        std::string replaysFolderHint() {
            if (disguised())
                return "Copy it into the replays folder instead (Saved macros > Open folder) and it will show below "
                       "with a Convert button.";
            return fmt::format("Copy it into GucciBot's replays folder instead ({}) and it will show below with a "
                               "Convert button.",
                               gucci::pathToString(replaysDir()));
        }

        bool writeAll(std::filesystem::path const& p, std::vector<uint8_t> const& bytes) {
            std::ofstream f(p, std::ios::binary);
            f.write(reinterpret_cast<char const*>(bytes.data()), (std::streamsize)bytes.size());
            return f.good();
        }

        std::string fileNameOf(std::filesystem::path const& p) {
            return gucci::pathToString(p.filename());
        }

        // `want` itself if nothing is there, else "name (2).ext", "(3)"... next
        // to it, so a move never replaces a file (review 2026-10-20).
        std::filesystem::path freePath(std::filesystem::path const& want) {
            std::error_code ec;
            if (!std::filesystem::exists(want, ec))
                return want;
            auto const stem = want.stem().native();
            auto const ext = want.extension().native();
            for (int n = 2; n < 10000; n++) {
                auto candidate = want.parent_path() / stem;
                candidate += " (" + std::to_string(n) + ")";
                candidate += ext;
                if (!std::filesystem::exists(candidate, ec))
                    return candidate;
            }
            return want;
        }

        // A name no saved macro uses yet.
        std::string freeMacroName(std::string const& want) {
            auto* gb = GucciEngine::get();
            std::string const base = want.empty() ? std::string("Converted") : want;
            std::string name = base;
            for (int n = 2; !gb->findMacroFile(name).empty(); n++)
                name = fmt::format("{} ({})", base, n);
            return name;
        }

        // A format's name as the menu says it. While disguised GucciBot 1.x's
        // old .brrr is just an old 1.x macro: GBot never had a 1.x, and
        // nothing on screen says Brrr.
        std::string formatLabel(convert::Format const& f) {
            if (disguised() && f.id == "brr")
                return "Old 1.x macro";
            return branded(std::string(f.name));
        }

        // Another format's macro (the bytes of `src`), saved as a GucciBot one
        // in replays/ and named after `src`. One that was in the replays
        // folder moves to replays/converted (an old 1.x .brrr to
        // <name>.brrr.1x, next to its replacement), so it isn't offered again.
        // The name it was saved under goes to `savedAs`.
        std::pair<bool, std::string> convertMacroBytes(std::vector<uint8_t> const& bytes,
                                                       std::filesystem::path const& src, bool inReplays,
                                                       std::string* savedAs = nullptr) {
            auto const fname = fileNameOf(src);
            auto res = convert::read(bytes, fname, g_convertShift);
            if (!res.ok())
                return {false, fmt::format("{}: {}", fname, res.error)};
            auto& m = res.macro;
            // Named the way the macro list names files (reloadMacroList), so the
            // new macro shows and loads under the name it was converted to. One
            // that an older GucciBot exported under a garbled name gets its own
            // back (macronames::nameOf).
            std::string stem = macronames::nameOf(src.stem());
            for (std::string_view inner : {".gdr", ".mhr"})  // "x.gdr.json" leaves ".gdr" on the stem
                if (stem.size() > inner.size() && stem.ends_with(inner))
                    stem.resize(stem.size() - inner.size());
            auto const dir = replaysDir();
            std::error_code ec;
            bool const oldBrrr = res.format->id == "brr";
            // An old 1.x .brrr gives up its name to the new one: it moves aside
            // first, and comes back if the new one can't be written.
            std::filesystem::path aside;
            if (inReplays && oldBrrr) {
                auto want = src;
                want += ".1x";
                aside = freePath(want);
                std::filesystem::rename(src, aside, ec);
                if (ec)
                    return {false, fmt::format("Couldn't move the old {} aside: {}", fname, ec.message())};
            }
            std::string const name = freeMacroName(stem);
            m.name = name;
            std::string const ext = plainMacroExtension();
            auto const target = dir / pathFromUtf8(name + ext);
            if (!writeAll(target, convert::toGucciBot(m))) {
                std::filesystem::remove(target, ec);
                if (!aside.empty())
                    std::filesystem::rename(aside, src, ec);
                return {false, fmt::format("Couldn't save {}{}.", name, ext)};
            }
            std::string moveNote;
            if (inReplays && !oldBrrr) {
                std::filesystem::create_directories(dir / "converted", ec);
                std::filesystem::rename(src, freePath(dir / "converted" / src.filename()), ec);
                if (ec)
                    moveNote = fmt::format("\nThe original stayed in the replays folder ({}).", ec.message());
            }
            GucciEngine::get()->reloadMacroList();
            std::string msg = fmt::format("{} ({}) is now \"{}\": {} inputs at {} TPS.", fname,
                                          formatLabel(*res.format), name, m.inputs.size(), m.tps);
            for (auto const& n : m.notes)
                msg += "\n" + n;
            msg += moveNote;
            if (savedAs)
                *savedAs = name;
            return {true, msg};
        }

        // A macro in the replays folder, converted (its Convert button).
        std::pair<bool, std::string> convertMacroFile(std::filesystem::path const& src) {
            std::string unreadable;
            auto const bytes = readAll(src, &unreadable);
            if (!unreadable.empty())
                return {false, unreadable};
            return convertMacroBytes(bytes, src, true);
        }

        // GucciBot (2026-10-23): Import a macro keeps what it imports, after
        // anticroom's antics-counter beta.6 changelog ("imported macros
        // copied into the mod's macros folder with the date first imported;
        // Import opens that folder"). The picked file is kept in
        // replays/imported as "YYYY-MM-DD <its name>", dated the day it first
        // came in, once however often it comes in again; the macro list
        // doesn't look in there (it reads replays/ itself only).
        // replays/imported/index.json remembers, by each file's SHA-256, the
        // macro it became at each Shift frames nudge, so importing the same
        // file again selects that macro instead of making "Name (2)".
        std::filesystem::path importedDir() {
            return replaysDir() / "imported";
        }

        // Today as YYYY-MM-DD, local time; empty if the clock can't say.
        std::string todayDate() {
            std::time_t const t = std::time(nullptr);
            std::tm tm{};
#ifdef _WIN32
            if (localtime_s(&tm, &t) != 0)
                return "";
#else
            if (!localtime_r(&t, &tm))
                return "";
#endif
            char buf[16];
            return std::strftime(buf, sizeof buf, "%Y-%m-%d", &tm) ? std::string(buf) : std::string();
        }

        // The "YYYY-MM-DD" a kept copy's name starts with, or empty.
        std::string datePrefixOf(std::string const& name) {
            if (name.size() < 11 || name[10] != ' ')
                return "";
            for (size_t i = 0; i < 10; ++i)
                if ((i == 4 || i == 7) ? name[i] != '-' : !std::isdigit(static_cast<unsigned char>(name[i])))
                    return "";
            return name.substr(0, 10);
        }

        bool sameBytes(std::filesystem::path const& p, std::vector<uint8_t> const& bytes) {
            std::error_code ec;
            auto const size = std::filesystem::file_size(p, ec);
            return !ec && size == bytes.size() && readAll(p) == bytes;
        }

        std::string textAt(matjson::Value const& v, std::string_view key) {
            auto text = v[key].asString();
            return text ? std::move(text).unwrap() : std::string();
        }

        // GucciBot (2026-10-23): the macro an import made is that file's only
        // while it is still the macro the import wrote. Deleting or renaming a
        // macro frees its name, and whatever takes the name next (another file
        // imported under the same name, a recording saved as it) isn't the
        // first file's: picking that one again selected the other macro and
        // said to delete it. So imported/index.json keeps the SHA-256 of the
        // macro file each import wrote ("macroSha256", by nudge as "macros"
        // is), and a name an import takes goes from every other file's entry.
        std::string fileSha256(std::filesystem::path const& file) {
            std::string unreadable;
            auto const bytes = readAll(file, &unreadable);
            if (!unreadable.empty())
                return "";
            return geode::sha256(std::span<uint8_t const>(bytes)).toString();
        }

        std::string macroFileSha256(std::string const& name) {
            auto const file = GucciEngine::get()->findMacroFile(name);
            return file.empty() ? "" : fileSha256(file);
        }

        // GucciBot (2026-12-24): a macro an older build made of another bot's
        // file plays its TPS changes one frame early now (macro_convert.hpp).
        // Said once, when it's loaded. The key of an import with a frame shift
        // ("0+1") has "+tps" on it since; TcBot's has no shift. A GucciBot
        // macro's key is "0", and its changes are right as they are.
        // `file` is the one that was loaded: two macros can have one name in two
        // themes' formats, and findMacroFile could name the other.
        void noteOldTpsImport(std::string const& name, std::filesystem::path const& file) {
            auto const& acts = GucciEngine::get()->replay.m_actionAtom.m_actions;
            if (std::none_of(acts.begin(), acts.end(),
                             [](auto const& x) { return x.m_type == gb::ActionType::TPS && x.m_frame > 1; }))
                return;
            auto const indexFile = importedDir() / "index.json";
            auto parsed = geode::utils::file::readJson(indexFile);
            auto const hash = fileSha256(file);
            if (!parsed || !parsed.unwrap().isObject() || hash.empty())
                return;
            auto index = std::move(parsed).unwrap();
            for (auto& entry : index) {
                auto const& seen = std::as_const(entry);
                auto const from = textAt(seen, "file");
                if (!seen["macroSha256"].isObject() || seen["toldTps"].asBool().unwrapOr(false))
                    continue;
                for (auto const& wrote : seen["macroSha256"]) {
                    auto const key = wrote.getKey().value_or("");
                    if (wrote.asString().unwrapOr("") != hash || key.ends_with("+tps") ||
                        (key.find('+') == std::string::npos && !from.ends_with(".tcm")))
                        continue;
                    showNotice(fmt::format("\"{}\" was imported by an older {}, so its TPS changes play one frame "
                                           "early now. Import {} again to fix that.",
                                           name, brandName(), from),
                               NotificationIcon::Warning, 8.f);
                    entry.set("toldTps", true);
                    (void)geode::utils::file::writeStringSafe(indexFile, index.dump());
                    return;
                }
            }
        }

        // `name` gone from an index entry's macros, and from their hashes.
        void forgetImportedName(matjson::Value& entry, std::string const& name) {
            if (!entry.isObject() || !std::as_const(entry)["macros"].isObject())
                return;
            std::vector<std::string> nudges;
            for (auto const& m : std::as_const(entry)["macros"]) {
                auto const key = m.getKey();
                auto const was = m.asString();
                if (key && was.isOk() && macronames::fromSaved(was.unwrap()) == name)
                    nudges.push_back(*key);
            }
            for (auto const& n : nudges)
                entry["macros"].erase(n);
            if (std::as_const(entry)["macroSha256"].isObject())
                for (auto const& n : nudges)
                    entry["macroSha256"].erase(n);
        }

        // A GucciBot macro from somewhere else, copied into replays/ as it
        // is, under a free name (it used to be refused as "already a GucciBot
        // macro").
        std::pair<bool, std::string> copyGucciBotMacro(std::vector<uint8_t> const& bytes,
                                                       std::filesystem::path const& src, std::string& savedAs) {
            auto const fname = fileNameOf(src);
            convert::Macro m;
            std::string err;
            if (!convert::fromGucciBot(bytes, m, err))
                return {false, fmt::format("{}: {}", fname, err)};
            auto const known = knownMacroExtensions();
            std::string ext = gucci::pathToString(src.extension());
            if (std::find(known.begin(), known.end(), ext) == known.end())
                ext = plainMacroExtension();
            std::string const name = freeMacroName(macronames::nameOf(src.stem()));
            auto const target = replaysDir() / pathFromUtf8(name + ext);
            if (!writeAll(target, bytes)) {
                std::error_code ec;
                std::filesystem::remove(target, ec);
                return {false, fmt::format("Couldn't save {}{}.", name, ext)};
            }
            GucciEngine::get()->reloadMacroList();
            savedAs = name;
            std::string msg = fmt::format("{} is a GucciBot macro, copied in as \"{}\": {} inputs at {} TPS.", fname,
                                          name, m.inputs.size(), m.tps);
            if (g_convertShift != 0)
                msg += "\nShift frames isn't used on a GucciBot macro: it came in as it was.";
            return {true, msg};
        }

        // What a sidecar holds, for the import's note.
        std::string sidecarWords(std::string const& ext) {
            if (ext == ".fwac")
                return "frame windows";
            if (ext == ".fw")
                return "older frame windows";
            if (ext == ".path")
                return "macro path";
            if (ext == ".trainer")
                return "Trainer progress";
            if (ext == ".start")
                return "way to start";
            return ext;
        }

        // GucciBot (2026-11-16): a shared macro with its windows (the .zip
        // Share my windows saves, tools/share_bundle), unpacked into replays/
        // under a name no macro has and none of whose sidecars are there
        // either (an orphan from a macro deleted by hand stays), its sidecars
        // in replays/sidecars named after the new file. Nothing is written
        // when anything in it is wrong, and a part-written one is taken away.
        std::pair<bool, std::string> unpackSharedMacro(std::vector<uint8_t> const& bytes,
                                                       std::filesystem::path const& src, std::string& savedAs,
                                                       bool& withWindows) {
            auto const fname = fileNameOf(src);
            bundle::Share share;
            std::string err;
            if (!bundle::unpack(bytes, share, err))
                return {false, fmt::format("{}: {}", fname, err)};
            convert::Macro m;
            if (!convert::fromGucciBot(share.macro, m, err))
                return {false, fmt::format("{}: the macro in it can't be read ({})", fname, err)};
            auto const inner = pathFromUtf8(share.macroFile);
            auto const known = knownMacroExtensions();
            std::string ext = gucci::pathToString(inner.extension());
            if (std::find(known.begin(), known.end(), ext) == known.end())
                ext = plainMacroExtension();
            // An older GucciBot packed it under its garbled name.
            std::string const base = macronames::nameOf(inner.stem());
            auto const dir = replaysDir();
            auto const sidecars = dir / "sidecars";
            auto* gb = GucciEngine::get();
            std::error_code ec;
            auto const taken = [&](std::string const& name) {
                if (!gb->findMacroFile(name).empty() || std::filesystem::exists(dir / pathFromUtf8(name + ext), ec))
                    return true;
                for (auto const& sc : share.sidecars)
                    if (std::filesystem::exists(sidecars / pathFromUtf8(name + ext + sc.ext), ec))
                        return true;
                // Any sidecar of that file name at all, not only the kinds in
                // this share: one left behind by a macro deleted by hand (its
                // .fw marks, its .path) would be loaded with the shared macro
                // and drawn over its windows (the ui2 review, 11-16).
                return !sidefiles::of(dir / pathFromUtf8(name + ext), known).empty();
            };
            std::string name = base;
            for (int n = 2; taken(name); n++) {
                if (n > 9999)
                    return {false, fmt::format("{}: no free name for it in the replays folder.", fname)};
                name = fmt::format("{} ({})", base, n);
            }
            auto const target = dir / pathFromUtf8(name + ext);
            std::vector<std::filesystem::path> written;
            auto const undo = [&]() {
                for (auto const& p : written)
                    std::filesystem::remove(p, ec);
            };
            if (!writeAll(target, share.macro)) {
                std::filesystem::remove(target, ec);
                return {false, fmt::format("Couldn't save {}{}.", name, ext)};
            }
            written.push_back(target);
            if (!share.sidecars.empty())
                std::filesystem::create_directories(sidecars, ec);
            std::string what;
            for (auto const& sc : share.sidecars) {
                auto const to = sidecars / pathFromUtf8(name + ext + sc.ext);
                if (!writeAll(to, sc.bytes)) {
                    written.push_back(to);
                    undo();
                    return {false, fmt::format("Couldn't save its {} in the sidecars folder.", sidecarWords(sc.ext))};
                }
                written.push_back(to);
                what += (what.empty() ? "" : ", ") + sidecarWords(sc.ext);
            }
            gb->reloadMacroList();
            savedAs = name;
            withWindows = std::any_of(share.sidecars.begin(), share.sidecars.end(), [](bundle::Share::Sidecar const& sc) {
                return sc.ext == ".fwac" || sc.ext == ".fw";
            });
            std::string msg = fmt::format("{} is a shared macro{}, unpacked as \"{}\": {} inputs at {} TPS", fname,
                                          share.level.empty() ? "" : " for " + share.level, name, m.inputs.size(),
                                          m.tps);
            msg += what.empty() ? ", with no windows in it." : fmt::format(", with its {}.", what);
            return {true, msg};
        }

        // What Import a macro does with the file picked.
        std::pair<bool, std::string> importMacroFile(std::filesystem::path const& picked) {
            auto* gb = GucciEngine::get();
            std::string unreadable;
            auto const bytes = readAll(picked, &unreadable);
            if (!unreadable.empty())
                return {false, unreadable + "\n" + replaysFolderHint()};
            auto const fname = fileNameOf(picked);
            if (bytes.empty())
                return {false, fmt::format("{}: The file is empty.", fname)};
            bool const ours = convert::isGucciBot(bytes);
            // A shared macro with its windows (Share my windows' .zip).
            bool const shared = !ours && bundle::looksLikeShare(bytes);
            std::error_code ec;
            // What keeps an import from selecting its macro, said for the note:
            // a recording, or what keeps a click on its row from loading it
            // (Calculate or a Pathfinder run, pages::macroLoadLock). Empty
            // when nothing does. GucciBot (2026-11-23): one rule for every
            // import; a re-import and a shared macro looked only at a
            // recording and Calculate's own run, so they loaded mid-Pathfinder.
            auto const selectLock = [gb]() -> std::string {
                if (gb->isRecording())
                    return "Not selected while you're recording: pick it in Saved macros after.";
                if (char const* const why = pages::macroLoadLock())
                    return fmt::format("Not selected. {}", why);
                return {};
            };
            // GucciBot (2026-11-24, 2.0.1, Nigel): an import never replaces a
            // macro that isn't saved (a recording just made, or carried on and
            // not saved since): loading would throw it away. A click on the
            // new macro's row still loads it.
            static constexpr char kUnsavedNote[] =
                "Not selected: the macro you have open isn't saved yet. Save it, then pick this one in Saved macros";
            // A macro that's already here is selected (loaded, as a click on
            // its row does), unless it already is (loading it again would drop
            // unsaved changes), a run is on, or the macro open isn't saved.
            auto const selectNote = [gb, &selectLock](std::string const& name) -> std::string {
                if (gb->replayName == name)
                    return ", already selected";
                if (!selectLock().empty())
                    return "";
                if (gb->replay.hasUnsavedInputs())
                    return fmt::format(". {}", kUnsavedNote);
                loadMacroByName(name);
                return ", now selected";
            };

            // Already one of the saved macros: nothing to bring in.
            if (ours && std::filesystem::equivalent(picked.parent_path(), replaysDir(), ec)) {
                auto const stem = gucci::pathToString(picked.stem());
                if (auto const listed = gb->findMacroFile(stem);
                    !listed.empty() && std::filesystem::equivalent(listed, picked, ec))
                    return {true, fmt::format("{} is already one of your saved macros{}.", fname, selectNote(stem))};
            }

            auto const dir = importedDir();
            auto const indexFile = dir / "index.json";
            auto index = matjson::Value::object();
            if (auto parsed = geode::utils::file::readJson(indexFile); parsed && parsed.unwrap().isObject())
                index = std::move(parsed).unwrap();
            else if (std::filesystem::exists(indexFile, ec))
                log::warn("[GucciBot] {} isn't readable JSON, starting it again", indexFile);
            std::string const hash = geode::sha256(std::span<uint8_t const>(bytes)).toString();
            matjson::Value const seen = std::as_const(index)[hash];
            // Keyed by the nudge, plus the format's own frame shift when it has
            // one ("0+1"). yBot's shift went from 0 to 1 (2026-11-18): an entry
            // an older build wrote for a .ybot ("0") then misses, and the file
            // is converted again instead of handing back the macro that played
            // one frame early. A Silicate file imported before converts once
            // more too; every other format keeps its key.
            std::string nudge = std::to_string(ours || shared ? 0 : g_convertShift);
            if (!ours && !shared) {
                if (auto const* f = convert::detect(bytes, fname); f && f->frameShift != 0)
                    nudge += fmt::format("+{}", f->frameShift);
                // GucciBot (2026-12-22): the same for a file with TPS changes,
                // which go one frame further now (macro_convert.hpp says why):
                // the macro an older build made of it would play them a tick
                // early.
                if (!convert::read(bytes, fname, g_convertShift).macro.tpsChanges.empty())
                    nudge += "+tps";
            }

            // Imported before, at this nudge, and that macro is still the one
            // the import wrote, byte for byte. An entry written before the
            // hashes were kept has none: that file is converted again.
            auto const was = macronames::fromSaved(textAt(seen["macros"], nudge));
            auto const wrote = textAt(seen["macroSha256"], nudge);
            if (!was.empty() && !wrote.empty() && macroFileSha256(was) == wrote) {
                auto const date = textAt(seen, "date");
                return {true, fmt::format("{} was first imported {} as \"{}\"{}. To import it afresh, delete that "
                                          "macro first.",
                                          fname, date.empty() ? "earlier" : "on " + date, was, selectNote(was))};
            }

            // Its copy here, if one is already kept (under any name).
            std::filesystem::path copy;
            if (auto const kept = pathFromUtf8(textAt(seen, "copy")).filename();
                !kept.empty() && sameBytes(dir / kept, bytes))
                copy = dir / kept;
            if (copy.empty())
                for (auto const& e : std::filesystem::directory_iterator(dir, ec)) {
                    std::error_code typeEc;
                    if (e.is_regular_file(typeEc) && e.path().filename() != "index.json" &&
                        sameBytes(e.path(), bytes)) {
                        copy = e.path();
                        break;
                    }
                }
            std::string date = textAt(seen, "date");
            if (date.empty() && !copy.empty())
                date = datePrefixOf(fileNameOf(copy));
            if (date.empty())
                date = todayDate();
            // Named for the file picked; a kept copy picked from here goes by
            // the name it came in with.
            std::filesystem::path original = picked.filename();
            if (!copy.empty() && std::filesystem::equivalent(copy, picked, ec)) {
                if (auto const first = pathFromUtf8(textAt(seen, "file")).filename(); !first.empty())
                    original = first;
                else if (!datePrefixOf(fname).empty())
                    original = pathFromUtf8(fname.substr(11));
            }

            std::string name;
            bool withWindows = false;
            auto [ok, msg] = ours     ? copyGucciBotMacro(bytes, original, name)
                             : shared ? unpackSharedMacro(bytes, original, name, withWindows)
                                      : convertMacroBytes(bytes, original, false, &name);
            if (!ok)
                return {false, msg};
            if (shared && g_convertShift != 0)
                msg += "\nShift frames isn't used on a shared macro: it came in as it was.";

            if (copy.empty()) {
                std::filesystem::create_directories(dir, ec);
                std::filesystem::path keptName(date.empty() ? std::string() : date + " ");
                keptName += original;
                auto const want = freePath(dir / keptName);
                if (writeAll(want, bytes))
                    copy = want;
                else
                    std::filesystem::remove(want, ec);
            }
            if (copy.empty())
                msg += "\nCouldn't keep a copy of the original in replays/imported.";
            else
                msg += fmt::format("\nFirst imported {}: the original is kept as imported/{}.",
                                   date.empty() ? "today" : date, fileNameOf(copy));

            matjson::Value entry = seen.isObject() ? seen : matjson::Value::object();
            matjson::Value macros = std::as_const(entry)["macros"].isObject() ? std::as_const(entry)["macros"]
                                                                               : matjson::Value::object();
            macros.set(nudge, name);
            matjson::Value hashes = std::as_const(entry)["macroSha256"].isObject()
                                        ? std::as_const(entry)["macroSha256"]
                                        : matjson::Value::object();
            if (auto const made = macroFileSha256(name); !made.empty())
                hashes.set(nudge, made);
            else
                hashes.erase(nudge);
            entry.set("file", gucci::pathToString(original));
            entry.set("date", date);
            if (!copy.empty())
                entry.set("copy", fileNameOf(copy));
            entry.set("macros", std::move(macros));
            entry.set("macroSha256", std::move(hashes));
            // The name is this file's now: another file's entry still holding
            // it (that macro deleted or renamed since) would select this one.
            for (auto& other : index)
                if (other.getKey() != hash)
                    forgetImportedName(other, name);
            index.set(hash, std::move(entry));
            std::filesystem::create_directories(dir, ec);
            if (auto written = geode::utils::file::writeStringSafe(indexFile, index.dump()); !written)
                msg += fmt::format("\nCouldn't update imported/index.json ({}), so importing it again makes a "
                                   "second macro.",
                                   written.unwrapErr());
            // Selected (loaded, as a click on its row does; a shared macro
            // windows and all), unless a run is on or the macro open isn't
            // saved (kUnsavedNote). GucciBot (2026-11-23,
            // Nigel's D1): a first import of any kind, as a re-import and a
            // shared macro already were; it used to wait for a click on its
            // row.
            if (auto const why = selectLock(); !why.empty()) {
                msg += "\n" + why;
            } else if (gb->replayName == name) {
                // The macro in memory goes by this name but has no file (a new
                // recording not saved yet): loading would throw it away.
                msg += fmt::format("\nNot selected: the macro you have open is also called \"{}\" and isn't saved. "
                                   "Save it under another name, then pick this one in Saved macros.",
                                   name);
            } else if (gb->replay.hasUnsavedInputs()) {
                msg += fmt::format("\n{}.", kUnsavedNote);
            } else {
                loadMacroByName(name);
                if (gb->replayName != name)
                    msg += "\nCouldn't select it: pick it in Saved macros.";
                else
                    msg += shared && withWindows ? "\nIt's selected: open its level to see the windows."
                                                 : "\nIt's selected.";
            }
            return {true, msg};
        }

    } // namespace

    void warnNotice(std::string const& text, float seconds) {
        showNotice(text, NotificationIcon::Warning, seconds);
    }

    // Import a macro's own path, for the picker's result and Assistant
    // Access's test hook (gucci_share import): the same note under Saved
    // macros either way.
    std::pair<bool, std::string> importMacroFromFile(std::filesystem::path const& picked) {
        // Anything that throws on the way is a note, not a crash.
        try {
            std::tie(g_rowNoteOk, g_rowNote) = importMacroFile(picked);
        } catch (std::exception const& e) {
            g_rowNoteOk = false;
            g_rowNote = fmt::format("Couldn't import {}: {}", fileNameOf(picked), e.what());
        }
        return {g_rowNoteOk, g_rowNote};
    }

    namespace {

        std::filesystem::path exportsDir() {
            return replaysDir() / "exports";
        }

        // A saved macro written out in another bot's format, to replays/exports.
        std::pair<bool, std::string> exportMacro(std::string const& name, convert::Format const& f,
                                                 std::string const& ext = "") {
            auto const file = GucciEngine::get()->findMacroFile(name, ext);
            if (file.empty())
                return {false, fmt::format("Couldn't find \"{}\".", name)};
            convert::Macro m;
            std::string err;
            if (!convert::fromGucciBot(readAll(file), m, err))
                return {false, err};
#if GB_GEODE6
            // The game it runs in, not the converter's default (GD 2.2081).
            m.gameVersion = 2.2091;
#endif
            auto const out = convert::write(m, f);
            if (!out.error.empty())
                return {false, out.error};
            std::error_code ec;
            std::filesystem::create_directories(exportsDir(), ec);
            auto const path = exportsDir() / pathFromUtf8(name + std::string(f.ext));
            if (!writeAll(path, out.bytes))
                return {false, fmt::format("Couldn't save {}.", fileNameOf(path))};
            std::string msg = fmt::format("Saved exports/{} ({}).", fileNameOf(path), f.name);
            for (auto const& n : m.notes)
                msg += "\n" + n;
            for (auto const& n : out.notes)
                msg += "\n" + n;
            return {true, msg};
        }

        // Import from anywhere: the file picker, the BIG BRRRR track picker's
        // crash-safe way (pages/themes.cpp): an arc coroutine, the handle
        // dropped, the result handed over on the main thread.
        struct PickedMacro {
            bool ready = false;
            std::optional<std::filesystem::path> path;
            std::string error;
        };
        PickedMacro s_pickedMacro;
        bool s_macroPickPending = false;

        // GucciBot (2026-10-23): where the picker opens, replays/imported
        // (made if it isn't there), per antics-counter beta.6's "Import opens
        // that folder". Windows and macOS only: Geode hands Android's launcher
        // just the folder's last name, and iOS writes an empty file at the
        // path and doesn't open there.
        std::optional<std::filesystem::path> importPickerFolder() {
#if defined(GEODE_IS_DESKTOP)
            std::error_code ec;
            std::filesystem::create_directories(importedDir(), ec);
            if (std::filesystem::is_directory(importedDir(), ec))
                return importedDir();
#endif
            return std::nullopt;
        }

        arc::Future<int> pickMacroTask(std::optional<std::filesystem::path> folder) {
            geode::utils::file::FilePickOptions options;
            options.defaultPath = gucci::geodePath(folder);
            geode::utils::file::FilePickOptions::Filter macros{
                "Macros",
                {"*.gdr", "*.gdr2", "*.json", "*.slc", "*.scbf1", "*.tcm", "*.ttr3", "*.ybot", "*.xd", "*.mhr", "*.echo",
                 "*.replay", "*.zbf", "*.kd", "*.rush", "*.freplay", "*.xbot", "*.url", "*.txt", "*.brrr", "*.gbot",
                 "*.zip"}};  // .zip: a shared macro with its windows (Share my windows)
            // GucciBot's own under every theme (.juice, .solar, a custom
            // theme's...): importing takes any of them (copyGucciBotMacro),
            // but the filter only listed .brrr and .gbot, and on macOS a
            // filter is the only types that can be picked.
            for (auto const& ext : knownMacroExtensions())
                macros.files.insert("*" + ext);
            options.filters.push_back(std::move(macros));
            geode::utils::file::PickResult result =
                co_await geode::utils::file::pick(geode::utils::file::PickMode::OpenFile, options);
            // Windows fails the whole pick, before the dialog shows, when it
            // can't open at the folder (Geode's nfdwin.cpp): then without it.
            if (options.defaultPath && result.isErr() && result.unwrapErr() == "Unable to set default path to dialog") {
                options.defaultPath.reset();
                result = co_await geode::utils::file::pick(geode::utils::file::PickMode::OpenFile, std::move(options));
            }
            PickedMacro got;
            got.ready = true;
            if (result.isOk())
                got.path = gucci::stdPath(std::move(result).unwrap());
            else
                got.error = std::move(result).unwrapErr();
            geode::queueInMainThread([got = std::move(got)]() mutable {
                s_pickedMacro = std::move(got);
                s_macroPickPending = false;
            });
            co_return 0;
        }

        // Under the list: other bots' macros found in the replays folder, and
        // the way to bring one in from anywhere.
        void foreignMacrosSection() {
            auto* gb = GucciEngine::get();
            if (s_pickedMacro.ready) {
                PickedMacro got = std::move(s_pickedMacro);
                s_pickedMacro = PickedMacro{};
                if (!got.error.empty()) {
#if defined(GEODE_IS_ANDROID)
                    // GucciBot (2026-10-23), after anticroom's antics-counter
                    // beta.6 changelog ("might have fixed the Android
                    // permission error when importing macros"). Geode's
                    // launcher sends this same "Permission error" when the
                    // picker is cancelled, when the file has no real path, and
                    // when all-files access is refused, so the note fits all
                    // three and gives the way round the picker.
                    g_rowNote = fmt::format("No file came back from the picker ({}). If you chose one, Android "
                                            "didn't let GucciBot open it. {}",
                                            got.error, replaysFolderHint());
#else
                    g_rowNote = fmt::format("The file picker failed: {}\n{}", got.error, replaysFolderHint());
#endif
                    g_rowNoteOk = false;
                } else if (got.path) {
                    importMacroFromFile(*got.path);
                }
            }
            kit::Section("From other bots");
            kit::Hint(branded(fmt::format("GDR, Silicate, TcBot, ToastyReplay, yBot, xdBot, Mega Hack, Echo and more, "
                                          "and {}. Drop them in the replays folder, or import one (or a GucciBot "
                                          "macro, or the .zip Share my windows saves, which brings its windows too) "
                                          "from anywhere: the original stays where it was, a copy dated the "
                                          "day it first came in is kept in replays/imported, and importing it again "
                                          "selects the macro it became.",
                                          disguised() ? "old 1.x macros" : "GucciBot 1.x's old .brrr"))
                          .c_str());
            ImGui::BeginDisabled(s_macroPickPending || gb->isRecording());
            if (kit::Button(s_macroPickPending ? "Choosing..." : "Import a macro")) {
                s_macroPickPending = true;
                // The handle is a temporary: dropping it detaches the task.
                (void)geode::async::runtime().spawn(pickMacroTask(importPickerFolder()));
            }
            if (!gb->foreignMacros.empty()) {
                ImGui::SameLine();
                if (kit::Button(fmt::format("Convert all {}", gb->foreignMacros.size()).c_str(), Tone::Accent)) {
                    auto const names = gb->foreignMacros;
                    int done = 0;
                    std::string failed;
                    for (auto const& n : names) {
                        auto const [ok, msg] = convertMacroFile(replaysDir() / pathFromUtf8(n));
                        if (ok)
                            done++;
                        else
                            failed += "\n" + msg;
                    }
                    g_rowNoteOk = failed.empty();
                    g_rowNote = fmt::format("Converted {} of {}.{}", done, names.size(), failed);
                }
            }
            ImGui::EndDisabled();
            kit::RowBegin("Shift frames", "If a converted macro dies early, try one frame either way");
            // kit's slider (the same ImGui slider, full width) so the test
            // tools see it: gucci_ui reads it, gucci_ui_press types into it.
            kit::SliderInt("convertshift", &g_convertShift, -3, 3, g_convertShift == 0 ? "as saved" : "%+d");
            kit::RowEnd();
            // Each file's format, found once (nullptr: none).
            static std::map<std::string, convert::Format const*> s_formatOf;
            std::string convertNow;
            for (auto const& n : gb->foreignMacros) {
                ImGui::PushID(n.c_str());
                auto it = s_formatOf.find(n);
                if (it == s_formatOf.end())
                    it = s_formatOf.emplace(n, convert::detect(readAll(replaysDir() / pathFromUtf8(n)), n)).first;
                ImGui::BeginDisabled(gb->isRecording());
                if (ImGui::SmallButton("Convert"))
                    convertNow = n;
                ImGui::EndDisabled();
                ImGui::SameLine();
                kit::NextLineIfFull(ImGui::CalcTextSize(n.c_str()).x);
                ImGui::TextUnformatted(n.c_str());
                ImGui::SameLine();
                // Named as shown, so a theme change shows.
                std::string const label =
                    it->second ? formatLabel(*it->second) : branded("not a format GucciBot knows");
                kit::NextLineIfFull(ImGui::CalcTextSize(label.c_str()).x);
                ImGui::TextDisabled("%s", label.c_str());
                ImGui::PopID();
            }
            if (!convertNow.empty())
                std::tie(g_rowNoteOk, g_rowNote) = convertMacroFile(replaysDir() / pathFromUtf8(convertNow));
        }

        // The AI pilot's play job (Pathfinder > Engine: AI > Start) queued or
        // running. It never sets the Mode, so the status chip read IDLE.
        bool aiRunning() {
            int const id = gucci::ai::pilot::live().job;
            if (!id)
                return false;
            try {
                auto const state = gucci::ai::job::status(id)["state"].asString().unwrapOr("");
                return state == "queued" || state == "running";
            } catch (...) {
                return false;
            }
        }

        // The "..." menu on a saved macro's row (a right click opens it too).
        // What it does is handed back, to run once the list has been drawn.
        std::function<void()> macroRowMenu(std::string const& name, std::string const& ext) {
            auto* gb = GucciEngine::get();
            static std::string s_menuFor, s_rename;
            static bool s_confirmDelete = false;
            // Keyed by the whole file name: the same name under another theme
            // is another row, with its own menu.
            if (s_menuFor != name + ext) {
                s_menuFor = name + ext;
                s_rename = name;
                s_confirmDelete = false;
            }
            std::function<void()> act;
            std::string const who = name;
            bool const recording = gb->isRecording();
            ImGui::BeginDisabled(recording);
            // Not while Calculate or a pathfinder runs (pages::macroLoadLock).
            char const* const loadLock = pages::macroLoadLock();
            if (ImGui::MenuItem("Load", nullptr, false, !loadLock))
                act = [who, ext] { loadMacroByName(who, ext); };
            if (loadLock && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                kit::Tooltip("%s", loadLock);
            // Calculate can't run under Legit only (hacks/legit.hpp), as the
            // card's and Compact Mode's Calculate buttons are greyed out.
            char const* const calcLock = !PlayLayer::get() ? "Open a level first"
                                         : legit::on()     ? legit::kReason
                                                           : loadLock;
            if (ImGui::MenuItem("Calculate", nullptr, false, !calcLock))
                act = [who, ext] {
                    loadMacroByName(who, ext);
                    GucciEngine::get()->analyzeFrameWindows();
                };
            if (calcLock && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                kit::Tooltip("%s", calcLock);
            // To the plain extension: .brrr, or GBot's own while disguised.
            std::string const plainExt = plainMacroExtension();
            if (!ext.empty() && ext != plainExt && ImGui::MenuItem(fmt::format("Convert to {}", plainExt).c_str()))
                act = [who, plainExt, ext] { g_rowNote = GucciEngine::get()->moveMacro(who, who, plainExt, ext); };
            if (ImGui::BeginMenu("Export as")) {
                for (auto const& f : convert::formats()) {
                    if (!f.canWrite)
                        continue;
                    if (ImGui::MenuItem(std::string(f.name).c_str())) {
                        convert::Format const* fp = &f;
                        act = [who, fp, ext] { std::tie(g_rowNoteOk, g_rowNote) = exportMacro(who, *fp, ext); };
                    }
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Open the exports folder"))
                    act = [] {
                        std::error_code ec;
                        std::filesystem::create_directories(exportsDir(), ec);
                        geode::utils::file::openFolder(exportsDir());
                    };
                ImGui::EndMenu();
            }
            ImGui::Separator();
            kit::InputText("rename", &s_rename, "new name");
            if (kit::Button("Rename", Tone::Plain, -1.f)) {
                std::string const to = s_rename;
                act = [who, to, ext] { g_rowNote = GucciEngine::get()->moveMacro(who, to, "", ext); };
                ImGui::CloseCurrentPopup();
            }
            ImGui::Separator();
            if (!s_confirmDelete) {
                if (kit::Button("Delete", Tone::Bad, -1.f))
                    s_confirmDelete = true;
            } else if (kit::Button("Really delete it?", Tone::Bad, -1.f)) {
                s_confirmDelete = false;
                act = [who, ext] { g_rowNote = deleteMacroFiles(who, ext); };
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();
            if (recording)
                kit::Hint("Stop recording first.");
            if (act) {
                g_rowNote.clear();
                g_rowNoteOk = false;
            }
            return act;
        }

        // Pause, Step back and Step forward, with a level open: the Frame
        // stepper card's buttons, and Compact Mode's (there the steps are < and
        // >, so the three fit on one line). Step back needs Backwards stepping.
        void stepButtons(bool compact) {
            auto& upd = GucciEngine::get()->updater;
            // Frame advance is a cheat: greyed out while Legit only is on.
            kit::LegitGate gate;
            float const arrow = compact ? ImGui::GetFrameHeight() : 0.f;
            float const pauseW = compact ? kit::Avail() - 2.f * (arrow + ImGui::GetStyle().ItemSpacing.x) : 0.f;
            if (kit::Button(upd.m_paused ? "Resume" : "Pause", Tone::Accent, pauseW))
                upd.togglePaused();
            ImGui::SameLine();
            ImGui::BeginDisabled(!upd.m_paused || !upd.m_backwardsStepping);
            if (kit::Button(compact ? "<" : "Step back", Tone::Plain, arrow))
                (void)upd.userStepBack();
            ImGui::EndDisabled();
            if (compact && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                kit::Tooltip(upd.m_backwardsStepping
                                 ? "Step back one tick"
                                 : "Step back one tick: needs Backwards stepping (Macro > Frame stepper)");
            ImGui::SameLine();
            ImGui::BeginDisabled(!upd.m_paused);
            if (kit::Button(compact ? ">" : "Step forward", Tone::Plain, arrow))
                upd.userStepForward();
            ImGui::EndDisabled();
            if (compact && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                kit::Tooltip("Step forward one tick");
        }

        // Pause, step and step back from the menu as well as by key, with
        // backwards stepping (it was on Hacks > Engine) right where it is used.
        void frameStepperCard() {
            auto* gb = GucciEngine::get();
            auto& upd = gb->updater;
#if defined(GEODE_IS_IOS)
            // No keys reach GucciBot on iOS (hacks/keybinds.cpp).
            kit::BeginCard("Frame stepper", "Pause and move one tick at a time.");
#else
            kit::BeginCard("Frame stepper", "Pause and move one tick at a time. The keys are in Settings > Keybinds.");
#endif
            if (PlayLayer::get()) {
                stepButtons(false);
            } else {
                kit::Hint("Open a level to step through it.");
            }
            if (stepbuttons::possible()) {
                bool show = stepbuttons::on();
                if (kit::SwitchRow("Buttons over the level",
                                   "Back, pause and forward on the screen: one finger holds the click, another steps",
                                   &show))
                    stepbuttons::setOn(show);
                if (show && PlayLayer::get() && kit::Button("Move them", Tone::Plain)) {
                    stepbuttons::startMoving();
                    setOpen(false);
                    Notification::create("Drag the buttons, then tap one", NotificationIcon::Info)->show();
                }
            }
            engineSwitch("Backwards stepping", "Step back while paused", &upd.m_backwardsStepping, "feat_backwards_step");
            if (upd.m_backwardsStepping) {
                int frames = static_cast<int>(upd.m_maxBackstepFrames);
                if (kit::SliderRow("Ticks kept for stepping back", nullptr, &frames, 10, 1000)) {
                    upd.m_maxBackstepFrames = static_cast<uint32_t>(frames);
                    Mod::get()->setSavedValue<int>("feat_back_step_count", frames);
                }
            }
            kit::EndCard();
        }

        // Game speed: under Tick rate (speedRows), and by itself on Compact
        // Mode's Practice tab.
        void gameSpeedRow(bool hints) {
            auto* gb = GucciEngine::get();
            kit::LegitGate gate;  // 1.00x while Legit only is on
            // Typed, not a slider: any speed, exactly (a slider was the only
            // way in, between 0.05x and 2x).
            float speed = static_cast<float>(gb->updater.m_speedhack);
            kit::RowBegin("Game speed", hints ? "Type it, e.g. 0.5 or 3 (1 is normal)" : nullptr);
            if (kit::InputFloat("speed", &speed, 0.05f, "%.2f") && speed >= 0.01f && speed <= 20.f) {
                gb->updater.m_speedhack = speed;
                Mod::get()->setSavedValue<double>("eng_speed", speed);
            }
            kit::RowEnd();
        }

        // GucciBot (2026-12-27): a rate typed while recording goes into the
        // macro from that tick on, and a recording that starts over goes back
        // to the rate it began at. Said here, with a way to keep the new one.
        void recordedRatesNote() {
            auto* gb = GucciEngine::get();
            size_t const changes = gb->isRecording() ? tpsChangesInMacro() : 0;
            if (changes == 0)
                return;
            double const now = gb->updater.m_tps, start = gb->replay.m_initialTPS;
            if (gb->replay.m_nextRunTakesRate) {
                kit::Note(fmt::format("The next recording starts at {:g} TPS.", now).c_str());
                return;
            }
            kit::Note(fmt::format("The new rate is in the macro from here on ({} in it so far). If you start over, it "
                                  "goes back to {:g} TPS.",
                                  changes == 1 ? "1 TPS change" : fmt::format("{} TPS changes", changes), start)
                          .c_str());
            if (now != start && kit::Button(fmt::format("Keep {:g} when I start over", now).c_str(), Tone::Plain))
                gb->replay.m_nextRunTakesRate = true;
        }

        // Tick rate and Game speed: the Speed card's rows, and Compact Mode's
        // (without the hints there).
        void speedRows(bool hints) {
            auto* gb = GucciEngine::get();
            // 240 TPS and 1.00x while Legit only is on (hacks/legit.hpp).
            kit::LegitGate gate;
            float tps = static_cast<float>(gb->updater.m_tps);
            float const tpsWas = tps;
            // A typed rate counts once it's finished (Enter or clicking away),
            // so a half-typed one ("4" on the way to 480) never runs or goes
            // into a recording; the - and + steps count at once.
#if GB_NATIVE_ENGINE
            kit::RowBegin("Tick rate", hints ? "Physics ticks per second" : nullptr);
            if (kit::InputFloatCommit("tps", &tps, 1.f, "%.0f") && tps >= 1.f && tps != tpsWas) {
#else
            // Only a rate GD can run here is taken (core/portable_tps.hpp):
            // any, with GD 2.2091's tick loop in (core/tick2209.hpp), else
            // 240, or 162 and up.
            bool const anyRate = gucci::portable_tps::runs(1.0);
            kit::RowBegin("Tick rate", !hints    ? nullptr
                                       : anyRate ? "Physics ticks per second"
                                                 : "Physics ticks per second: 240, or 162 and up on " GB_HERE);
            if (kit::InputFloatCommit("tps", &tps, 1.f, "%.0f") && tps >= 1.f && gucci::portable_tps::runs(tps) &&
                tps != tpsWas) {
#endif
                gb->updater.setTps(tps);
                Mod::get()->setSavedValue<double>("eng_tick_rate", tps);
                // Typed while recording, the change goes into the macro, so
                // playback switches rate on the same tick.
                if (gb->isRecording())
                    gb->recordTpsChange(tps);
            }
            kit::RowEnd();
            if (hints)
                recordedRatesNote();
            gameSpeedRow(hints);
        }

        void pageMacro() {
            auto* gb = GucciEngine::get();
            auto& actions = gb->replay.m_actionAtom.m_actions;

            // Anything switched on that breaks recording and playback
            // (core/setup_check.hpp).
            if (auto const& problems = setupcheck::current(); !problems.empty()) {
                std::string dismiss;
                kit::BeginCard("Heads up", "These can break recording and playback.");
                for (size_t i = 0; i < problems.size(); ++i) {
                    auto const& p = problems[i];
                    if (i)
                        kit::Gap();
                    kit::Paragraph(p.what.c_str(), Tone::Warn);
                    kit::Note(p.fix.c_str());
                    if (!p.modId.empty()) {
                        ImGui::PushID(static_cast<int>(i));
                        if (kit::Button("It's fine", Tone::Plain))
                            dismiss = p.modId;
                        ImGui::PopID();
                    }
                }
                kit::EndCard();
                if (!dismiss.empty())
                    setupcheck::dismissMod(dismiss);
            }
            // Mods "It's fine" was pressed for, with a way back.
            if (auto const ignored = setupcheck::dismissedNames(); !ignored.empty()) {
                kit::Hint(("Not warning about the checkpoint hooks of: " + ignored).c_str());
                if (kit::Button("Warn again", Tone::Plain))
                    setupcheck::undismissAll();
            }

            kit::BeginCard("Macro", "Record a run, or play one back.");
            int mode = gb->isRecording() ? 1 : gb->isPlaying() ? 2 : 0;
            const char* modes[] = {"Off", "Record", "Play"};
            // Record while a macro plays carries on from there (GitHub issue
            // #32); Record from Off is a fresh recording, even with a macro
            // loaded (GucciEngine::setModeFromMenu). Off only while Legit
            // only is on: recording and playing both count as a cheat.
            std::optional<kit::LegitGate> modeGate(std::in_place);
            if (kit::ChoiceRow("Mode",
                               "Switch to Record while a macro plays to carry on from there. The rest of the macro "
                               "is cut. Record from Off starts a new recording",
                               &mode, modes, 3))
                gb->setModeFromMenu(mode == 1   ? GucciEngine::Mode::Recording
                                    : mode == 2 ? GucciEngine::Mode::Playing
                                                : GucciEngine::Mode::Idle);
            modeGate.reset();
            kit::RowBegin("Name", nullptr);
            kit::InputText("name", &gb->replayName, "macro name");
            kit::RowEnd();

            kit::RowBegin("File", nullptr);
            char const* const needs = saveNeeds();
            ImGui::BeginDisabled(needs != nullptr);
            if (kit::Button("Save", Tone::Accent))
                saveLoadedMacro();
            ImGui::EndDisabled();
            saveQuestion();
            ImGui::SameLine();
            bool const canCalc = PlayLayer::get() && !actions.empty();
            ImGui::BeginDisabled(!canCalc || legit::on());  // a Calculate run is a cheat
            if (kit::Button("Calculate"))
                startCalculate();
            ImGui::EndDisabled();
            kit::RowEnd();
            saveNeedsRow(needs);
            // What Calculate needs, said plainly (11-16 test pass: Off said
            // only "Switch to playback mode first." after the press).
            bool const calcReady = canCalc && gb->isPlaying();
            kit::Hint(fmt::format("{} actions  |  {:.0f} TPS{}", actions.size(), gb->updater.m_tps,
                                  calcReady ? "" : "  |  Calculate needs a level open, a loaded macro and Play mode")
                          .c_str());
            saveNoteRow();
            if (macroAtOtherRate()) {
                double const own = gb->replay.m_initialTPS;
                kit::Note(fmt::format("This macro is from {:g} TPS and the game runs at {:g}. It only plays right at "
                                      "its own rate.",
                                      own, gb->updater.m_tps)
                              .c_str(),
                          Tone::Warn);
                if (kit::Button(fmt::format("Use {:g} TPS", own).c_str(), Tone::Plain)) {
                    gb->updater.setTps(own);
                    Mod::get()->setSavedValue<double>("eng_tick_rate", gb->updater.m_tps);
                }
            }
            if (!gb->startPosWarning.empty())
                kit::Note(gb->startPosWarning.c_str(), Tone::Warn);
            // Made on another GD version: it plays anyway, with this note.
            if (auto const gdWarn = gb->replay.gdVersionWarning(); !gdWarn.empty() && !actions.empty())
                kit::Note(gdWarn.c_str(), Tone::Warn);
            kit::EndCard();

            // Nigel's layout (2026-11-12): the tick rate and speed come first,
            // right under the macro, above Hitboxes.
            kit::BeginCard("Speed", nullptr);
            speedRows(true);
            kit::EndCard();

            // Nigel's layout (2026-10-18): hitboxes and the frame stepper sit
            // with the macro, not on a page of their own or down the Hacks page.
            // Hitborders (2026-11-02) go right under Hitboxes.
            pages::hitboxCard();
            pages::hitbordersCard();
            frameStepperCard();

            kit::BeginCard("Recording and playback", nullptr);
            engineSwitch("Block inputs during playback", "Only the macro presses buttons", &gb->replay.m_ignoreInputs,
                         "replay_block_inputs");
            engineSwitch("Mirror inputs", "While recording, in two-player levels: each player's press also presses for "
                                          "the other",
                         &gb->replay.m_mirrorInputs, "feat_mirror_inputs");
            if (gb->replay.m_mirrorInputs)
                engineSwitch("Mirror inverted", "The other player gets the opposite", &gb->replay.m_mirrorInverted,
                             "feat_mirror_inverted");
            engineSwitch("Maintain gravity",
                         "While recording: while a player is upside down, a hold records as a release and a release "
                         "as a hold. In a 2-player level each player follows its own key, and player 2 counts the "
                         "gravity it starts the dual with as upright, so with no key held it acts like a normal dual "
                         "player",
                         &gb->replay.m_maintainGravity, "feat_maintain_gravity");
            engineSwitch("Sub-tick clicks (CBF recording)", "Records each click where inside the tick you pressed it",
                         &gb->replay.m_scbfRecording, "scbf_recording");
            if (gb->replay.m_scbfRecording) {
#if !GB_NATIVE_ENGINE
                // It places a click by GD's own timestamp on the press against
                // GucciBot's clock (replay/scbf_input.cpp clockSeconds), which
                // nobody has checked on a phone or a Mac yet: if they disagree,
                // every click records on the tick's edge. The count below
                // shows which.
                // (The count is of clicks only since Nigel's D12, 2026-11-22:
                // releases are placed the same way but not counted.)
                kit::Note("Untested on " GB_HERE ". If the count below says every click landed on the edge, it "
                          "isn't working here yet.",
                          Tone::Warn);
#endif
                engineSwitch("Split the tick at each click", nullptr, &gb->replay.m_scbfTickSplit, "scbf_tick_split");
                // This records on whole ticks instead, silently.
                if (gb->updater.inputFpsActive())
                    kit::Note("Input FPS (Hacks > Engine) is set, so clicks record on whole input ticks: sub-tick "
                              "recording is off.",
                              Tone::Warn);
                // anticroom's count, which starts over at each respawn
                // (replay/scbf_input.hpp): clicks only, not releases (D12).
                else if (auto const& live = scbf::LiveRecorder::get(); live.recording())
                    kit::Hint(fmt::format("Clicks this attempt: {} placed in the tick, {} on the edge{}", live.placed(),
                                          live.aligned(), live.splitting() ? "" : " (splitting is off)")
                                  .c_str());
            }
            kit::EndCard();

            kit::BeginCard("Saving", nullptr);
            engineSwitch("Autosave at the level's end", nullptr, &gb->autosaveAtLevelEnd, "feat_autosave_end");
            if (engineSwitch("Autosave on a timer", "While recording", &gb->autosaveAtInterval, "feat_autosave_interval"))
                gb->applyIntervalAutosave();
            if (gb->autosaveAtInterval) {
                float minutes = static_cast<float>(gb->autosaveIntervalSec / 60.0);
                if (kit::SliderRow("Every", nullptr, &minutes, 0.5f, 30.f, "%.1f min")) {
                    gb->autosaveIntervalSec = minutes * 60.0;
                    Mod::get()->setSavedValue<double>("feat_autosave_interval_sec", gb->autosaveIntervalSec);
                    gb->applyIntervalAutosave();
                }
            }
            engineSwitch("Back up a macro before overwriting it", nullptr, &gb->replayBackupsEnabled,
                         "feat_replay_backups");
            kit::EndCard();

            kit::BeginCard("Saved macros", nullptr);
            static std::string s_filter;
            kit::InputText("filter", &s_filter, "search");
            if (kit::Button("Refresh"))
                gb->reloadMacroList();
            ImGui::SameLine();
            if (kit::Button("Open folder"))
                geode::utils::file::openFolder(gb->getReplayDir());
            ImGui::SameLine();
            static std::string s_checkReport;
            if (kit::Button("Check macro")) {
                auto report = macrocheck::check(actions);
                s_checkReport = report.ok() ? "No problems found." : fmt::format("{} problem(s):", report.findings.size());
                for (size_t i = 0; i < report.findings.size() && i < 20; ++i) {
                    auto const& f = report.findings[i];
                    s_checkReport += fmt::format("\nframe {}{}: {}", f.frame, f.lane >= 3 ? " (P2)" : "", macrocheck::name(f.problem));
                }
                // What it was made on, when the file says (2026-11-17).
                if (!gb->replay.m_madeOnGd.empty())
                    s_checkReport += fmt::format("\nMade on GD {}{}.", gb->replay.m_madeOnGd,
                                                 gb->replay.m_madeWithGb.empty()
                                                     ? std::string()
                                                     : " with GucciBot " + gb->replay.m_madeWithGb);
                if (auto const gdWarn = gb->replay.gdVersionWarning(); !gdWarn.empty())
                    s_checkReport += "\n" + gdWarn;
            }
            // Deleting the macro picked in the list below (the loaded one). Two
            // presses, so a slip doesn't lose a run; its sidecars go too, or a
            // new macro saved under the same name would take over the old one's
            // Calculate results and path. What is loaded stays loaded: saving
            // it again brings the file back.
            // Only while the Name field names the file that is loaded
            // (getCurrentPath gives m_loadedPath only then): a typed name
            // used to delete that other saved macro, and then say it was
            // still loaded.
            static std::string s_confirmDelete;
            static std::string s_deleteNote;
            std::error_code loadedEc;
            bool const namesLoadedFile = !gb->replayName.empty() && !gb->replay.m_loadedPath.empty() &&
                                         std::filesystem::exists(gb->replay.m_loadedPath, loadedEc) &&
                                         gb->replay.getCurrentPath() == gb->replay.m_loadedPath;
            if (namesLoadedFile && !gb->isRecording()) {
                ImGui::SameLine();
                if (s_confirmDelete != gb->replayName) {
                    if (kit::Button(fmt::format("Delete \"{}\"", gb->replayName).c_str(), Tone::Bad))
                        s_confirmDelete = gb->replayName;
                } else {
                    if (kit::Button("Really delete it?", Tone::Bad)) {
                        // The loaded file, not another theme's file of that name.
                        auto const why = deleteMacroFiles(
                            gb->replayName, gucci::pathToString(gb->replay.getCurrentPath().extension()));
                        s_deleteNote = why.empty()
                                           ? fmt::format("Deleted \"{}\". It is still loaded: Save brings it back.",
                                                         gb->replayName)
                                           : why;
                        s_confirmDelete.clear();
                    }
                    ImGui::SameLine();
                    if (kit::Button("Cancel"))
                        s_confirmDelete.clear();
                }
            }
            if (!s_deleteNote.empty())
                kit::Hint(s_deleteNote.c_str());
            if (!s_checkReport.empty())
                kit::Note(s_checkReport.c_str(), Tone::Muted);
            // The list follows the folder: a macro the Pathfinder saves, or one
            // copied in, shows up without pressing Refresh. The folder's write
            // time moves when a file is added, removed or renamed in it.
            // Opening the page (this card not drawn on the frame before) reads
            // the folder again: the time was only taken on the first look, so
            // a file copied in after launch but before the page was first
            // opened stayed out of the list until the next change or Refresh
            // (test pass 2026-11-10). "Not drawn on the frame before" is ImGui's
            // frame count skipping or, in case ImGui runs no frames while the
            // menu is hidden, a quarter second since the card was last drawn.
            {
                static auto s_lastLook = std::chrono::steady_clock::time_point{};
                static auto s_lastDrawnAt = std::chrono::steady_clock::time_point{};
                static std::filesystem::file_time_type s_lastWrite{};
                static int s_lastDrawn = -10;
                int const frame = ImGui::GetFrameCount();
                auto const now = std::chrono::steady_clock::now();
                bool const opened =
                    frame - s_lastDrawn > 1 || now - s_lastDrawnAt > std::chrono::milliseconds(250);
                s_lastDrawn = frame;
                s_lastDrawnAt = now;
                if (opened || now - s_lastLook > std::chrono::milliseconds(1500)) {
                    s_lastLook = now;
                    std::error_code ec;
                    auto const written = std::filesystem::last_write_time(gb->getReplayDir(), ec);
                    if (opened || (!ec && written != s_lastWrite))
                        gb->reloadMacroList();
                    if (!ec)
                        s_lastWrite = written;
                }
            }
            std::string lowered = s_filter;
            std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char c) { return std::tolower(c); });
            // A row's menu renames, converts or deletes, and each of those
            // reloads the list: that waits until the list has been drawn.
            std::function<void()> afterList;
            // As many rows past 1.40x Text size as at it (Look::roomScale).
            ImGui::BeginChild("##macros", ImVec2(0.f, 200.f * look().roomScale()), ImGuiChildFlags_FrameStyle);
            // One row per file, keyed by the whole file name (test pass
            // 2026-11-10, bug 2): one name saved under .juice and .solar is
            // two rows, each with its own id, theme tag and menu, so a click
            // on one never acts on the other.
            auto const loadedExt = gb->replayName.empty()
                                       ? std::string()
                                       : gucci::pathToString(gb->replay.getCurrentPath().extension());
            for (auto const& [name, ext] : gb->storedMacroFiles) {
                std::string n = name;
                std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return std::tolower(c); });
                if (!lowered.empty() && n.find(lowered) == std::string::npos)
                    continue;
                ImGui::PushID((name + ext).c_str());
                // The row, its "..." and its menu carry the macro's name for
                // Assistant Access (ui/probe.hpp).
                probe::Scope probeRow("macro", name);
                bool const isLoaded = name == gb->replayName && ext == loadedExt;
                // The theme it was saved under, unless that's the plain .brrr.
                // None while disguised (GBot): the tags name the themes.
                themes::Theme const* tagTheme = nullptr;
                std::string const tag = macroTag(ext, &tagTheme);
                auto const& style = ImGui::GetStyle();
                float const moreW = ImGui::CalcTextSize("...").x + style.FramePadding.x * 2.f;
                float const tagW = tag.empty() ? 0.f : ImGui::CalcTextSize(tag.c_str()).x + style.ItemSpacing.x;
                float const rowW = std::max(40.f, ImGui::GetContentRegionAvail().x - moreW - tagW - style.ItemSpacing.x);
                if (ImGui::Selectable(name.c_str(), isLoaded, ImGuiSelectableFlags_None, ImVec2(rowW, 0.f)) &&
                    !gb->isRecording()) {
                    if (char const* why = pages::macroLoadLock()) {
                        g_rowNote = why;
                        g_rowNoteOk = false;
                    } else {
                        loadMacroByName(name, ext);
                    }
                }
                if (probe::on())
                    probe::macroRow(name, ext, tag, isLoaded);
                ImGui::OpenPopupOnItemClick("##rowmenu", ImGuiPopupFlags_MouseButtonRight);
                if (!tag.empty()) {
                    ImGui::SameLine();
                    // In the tagged theme's accent where that reads on the
                    // list (a frame), else in the text colour: LemonadeBot's
                    // yellow is lost on a light theme, RondoBot's green on a
                    // dark one, a red on SolarBot's dark brown. Between themes
                    // the list had before the 2026-10-31 four (built in or
                    // the user's own) on a dark menu, a tag keeps its accent
                    // as it always has, so those looks don't change.
                    ImVec4 tagColor = tagTheme ? tagTheme->accent : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
                    auto const older = [](themes::Theme const& t) { return t.custom || t.id < themes::kRondoTheme; };
                    bool const asBefore = tagTheme && !look().pal.light && older(*tagTheme) && older(themes::active());
                    if (tagTheme && !asBefore && contrast(tagColor, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg)) < 3.f)
                        tagColor = ImGui::GetStyleColorVec4(ImGuiCol_Text);
                    ImGui::TextColored(tagColor, "%s", tag.c_str());
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("..."))
                    ImGui::OpenPopup("##rowmenu");
                if (ImGui::BeginPopup("##rowmenu")) {
                    if (auto act = macroRowMenu(name, ext))
                        afterList = std::move(act);
                    ImGui::EndPopup();
                }
                ImGui::PopID();
            }
            ImGui::EndChild();
            if (afterList)
                afterList();
            foreignMacrosSection();
            // Branded here, where it shows: the converter's messages
            // (tools/macro_convert) name GucciBot and can't call into ui/.
            if (!g_rowNote.empty())
                kit::Note(branded(g_rowNote).c_str(), g_rowNoteOk ? Tone::Good : Tone::Warn);
            kit::EndCard();
        }

        // Frame Editor, Macro Tools and Editor Tools as one tab (Nigel's
        // layout), each a tab of its own inside it.
        void pageMacroTools() {
            struct Tab {
                const char* name;
                void (*draw)();
            };
            static constexpr Tab kTabs[] = {
                {"Frame Editor", pages::editor},
                {"Macro Tools", pages::macroTools},
                {"Editor Tools", pages::editorTools},
            };
            // The search's index pass: every tab's contents, one after the
            // other (a tab bar would show only the first). The Windows layout
            // too: every tab's cards are windows of their own, all one click
            // away.
            if (search::indexing() || layout::drawingPage()) {
                for (auto const& t : kTabs) {
                    ImGui::PushID(t.name);
                    search::tabBegin(t.name);
                    t.draw();
                    search::tabEnd();
                    ImGui::PopID();
                }
                return;
            }
            if (ImGui::BeginTabBar("##macrotools")) {
                for (auto const& t : kTabs) {
                    // A search result on another tab switches to it.
                    ImGuiTabItemFlags const flags = search::selectTab(t.name) ? ImGuiTabItemFlags_SetSelected : 0;
                    if (ImGui::BeginTabItem(t.name, nullptr, flags)) {
                        search::tabBegin(t.name);
                        t.draw();
                        search::tabEnd();
                        ImGui::EndTabItem();
                    }
                }
                ImGui::EndTabBar();
            }
        }

        // The Hacks page's switches that Compact Mode's Practice tab has too
        // (without the hints there).
        void noclipRow(bool hints) {
            cheatSwitch("Noclip", hints ? "Pass through hazards" : nullptr, &GucciEngine::get()->noclipEnabled,
                        "hack_noclip");
        }
        void instantRespawnRow(bool hints) {
            engineSwitch("Instant respawn", hints ? "Respawn the moment you die" : nullptr,
                         &GucciEngine::get()->hackRespawnInstant, "hack_respawn_instant");
        }
        void practiceRangeRow(bool hints) {
            cheatSwitch("Practice range", hints ? "Shows the loaded macro's clicks near you in the level" : nullptr,
                        &GucciEngine::get()->practiceRangeEnabled, "practice_range");
        }
        void macroPathRow(bool hints) {
            cheatSwitch("Macro path", hints ? "Draws the loaded macro's path and its clicks in the level" : nullptr,
                        &GucciEngine::get()->showMacroPath, "show_macro_path");
        }

        void pageHacks() {
            auto* gb = GucciEngine::get();
            auto& upd = gb->updater;
            kit::BeginCard("Gameplay", nullptr);
            noclipRow(true);
            if (gb->noclipEnabled)
                engineSwitch("Flash on a blocked death", "Tints the player when noclip saves you", &gb->noclipDeathFlash,
                             "hack_noclip_flash");
            if (safemode::forced()) {
                // A test run forced it on for this launch (hacks/safemode.hpp):
                // shown on, and the switch is left alone - it's the user's.
                bool on = true;
                ImGui::BeginDisabled();
                kit::SwitchRow("Safe mode", "On for this launch (a test run turned it on)", &on);
                ImGui::EndDisabled();
            } else {
                engineSwitch("Safe mode", "No progress or stats are saved", &gb->protectedMode, "hack_safe_mode");
            }
            // Mega Hack's kind of switch (Nigel, 2026-11-02): everything safe
            // mode counts as a cheat, off at once and kept off. hacks/legit.hpp.
            {
                bool legitOnly = legit::on();
                if (kit::SwitchRow("Legit only",
                                   "Turns off everything that counts as a cheat and keeps it off. Turn it off to get "
                                   "your settings back",
                                   &legitOnly))
                    legit::setOn(legitOnly);
            }
            instantRespawnRow(true);
            engineSwitch("Auto retry", "Respawn after your own delay instead of GD's", &gb->hackAutoRetry,
                         "hack_auto_retry");
            if (gb->hackAutoRetry && !gb->hackRespawnInstant) {
                kit::RowBegin("Respawn delay", "Seconds from a death to the respawn, 0 to 10");
                if (kit::InputFloat("retrydelay", &gb->hackAutoRetryDelay, 0.1f, "%.2f s")) {
                    gb->hackAutoRetryDelay = std::clamp(gb->hackAutoRetryDelay, 0.f, 10.f);
                    saveFloat("hack_auto_retry_delay", gb->hackAutoRetryDelay);
                }
                kit::RowEnd();
            }
            cheatSwitch("Force platformer", "Levels you open play as platformer levels", &gb->hackForcePlatformer,
                         "hack_force_platformer");
            // Saved, and its seed, like the other switches (Nigel,
            // 2026-11-15): they only act while recording, which safe mode
            // already counts as a cheat. Until then both reset at each launch.
            engineSwitch("RNG lock", "While recording: every attempt starts from the seed below", &gb->rngLocked,
                         "hack_rng_lock");
            if (gb->rngLocked) {
                // The seed recordings start from while locked (hook_playlayer.cpp
                // reads it); about.md promises one of your choosing.
                int seed = static_cast<int>(gb->rngSeedVal);
                kit::RowBegin("Seed", "Recordings start from this seed");
                if (kit::InputInt("rngseed", &seed, 1)) {
                    gb->rngSeedVal = static_cast<uint32_t>(seed);
                    Mod::get()->setSavedValue<int64_t>("hack_rng_seed", static_cast<int64_t>(gb->rngSeedVal));
                }
                kit::RowEnd();
            }
            kit::EndCard();

            pages::noclipAccuracyCard();
            pages::playerBoxCard();
            pages::legacyCard();

            kit::BeginCard("Visual", nullptr);
            // It takes the levels opened with it on (GucciBot.hpp,
            // layoutLevel): switched while a level is open, it says what that
            // means for this one.
            const char* layoutHint = "Levels you open show only the gameplay, in plain colors";
            if (PlayLayer::get() && gb->layoutMode != gb->layoutLevel)
                layoutHint = gb->layoutMode ? "Open this level again to see its layout"
                                            : "This level stays a layout until you close it";
            cheatSwitch("Layout mode", layoutHint, &gb->layoutMode, "hack_layout_mode");
            cheatSwitch("No mirror effect", nullptr, &gb->noMirrorEffect, "hack_no_mirror");
            if (gb->noMirrorEffect)
                engineSwitch("Only while recording", "Playback and renders keep GD's mirror portals",
                             &gb->noMirrorRecordingOnly, "hack_no_mirror_recording_only");
            engineSwitch("Hide attempts", nullptr, &gb->hackHideAttempts, "hack_hide_attempts");
            engineSwitch("Hide percentage", nullptr, &gb->hackHidePercentage, "hack_hide_percentage");
            engineSwitch("No death flash", nullptr, &gb->hackNoSpikeFlash, "hack_no_flash");
            // Only looks, so engineSwitch, not cheatSwitch (Nigel, 2026-11-21).
            engineSwitch("Icon hack",
                         "Every icon, color, trail, death effect and ship fire is yours to pick while it's on. Only "
                         "looks: nothing else unlocks",
                         &gb->hackIconHack, "hack_icon_hack");
            practiceRangeRow(true);
            macroPathRow(true);
            if (gb->showMacroPath) {
                if (kit::SliderRow("Marker size", nullptr, &gb->macroPathMarkerSize, 2.f, 24.f, "%.0f"))
                    saveFloat("macro_path_marker_size", gb->macroPathMarkerSize);
                if (kit::SliderRow("Line opacity", nullptr, &gb->macroPathLineOpacity, 0.05f, 1.f, "%.2f"))
                    saveFloat("macro_path_line_opacity", gb->macroPathLineOpacity);
                // The trainers' reveal (JMF Trainer Mode): the path only as far
                // as your best, plus a little ahead.
                engineSwitch("Only up to your best",
                             "The path stops a little past the farthest you've gotten with this macro loaded (saved "
                             "with the macro)",
                             &gb->trainerRevealEnabled, "trainer_reveal");
                if (gb->trainerRevealEnabled &&
                    kit::SliderRow("Show ahead", "How far past your best", &gb->trainerRevealBuffer, 0.f, 600.f,
                                   "%.0f units"))
                    saveFloat("trainer_reveal_ahead", gb->trainerRevealBuffer);
            }
            kit::EndCard();

            pages::predictionCard();
            pages::hudCard();

            kit::BeginCard("Engine", nullptr);
            engineSwitch("Lock delta", "Fixed physics step per tick", &upd.m_lockDelta, "feat_lock_delta");
            engineSwitch("Auto flip on death", "With Prevent death on: flips your hold (press or let go) once it steps "
                                               "back or stops", &upd.m_autoFlipOnDeath, "feat_auto_flip");
            engineSwitch("Audio pitch follows speed", "Music and sounds play faster or slower with the game speed",
                         &upd.m_speedhackAudio, "feat_audio_pitch");
            engineSwitch("Scroll speed fix", "Renders with audio only, with Lock delta on: keeps the level in time with "
                                             "the music", &upd.m_ssbFix, "feat_scroll_speed_fix");
#if GB_NATIVE_ENGINE
            engineSwitch("High TPS precision", "Scales GD's velocity rounding with the tick rate. Changes physics",
                         &upd.m_highTpsPrecision, "updater_highTpsPrecision");
#else
            // It does nothing off Windows (hook_playerobject.cpp,
            // yVelocityQuantum), so it shows off and can't be switched on;
            // the saved choice is left alone.
#if GB_GD2091_SITES
            // GD 2.2091 on Windows: it works while its two rounding midhooks
            // are in, and the grayed row stands in when they aren't.
            if (gucci::tick2209::highTpsReady())
                engineSwitch("High TPS precision", "Scales GD's velocity rounding with the tick rate. Changes physics",
                             &upd.m_highTpsPrecision, "updater_highTpsPrecision");
            else
#endif
            {
                bool off = false;
                ImGui::BeginDisabled();
#if GB_GEODE6 && defined(GEODE_IS_WINDOWS)
                // Windows too, so not "Windows only".
                kit::SwitchRow("High TPS precision",
                               "Not on GD 2.2091 yet. A macro made with it on won't replay the same here", &off);
#else
                kit::SwitchRow("High TPS precision",
                               "Windows only for now. A macro made with it on won't replay the same here", &off);
#endif
                ImGui::EndDisabled();
            }
#endif
            // It keeps its own step-back ticks while on (GucciUpdater::
            // keepsStepBacks), so it works with Backwards stepping off.
            cheatSwitch("Prevent death", "Steps back instead of dying", &upd.m_preventDeath, "feat_prevent_death");
            float inputFps = static_cast<float>(upd.m_inputFps);
            kit::RowBegin("Input FPS", "While recording, clicks land only on this many ticks a second (sub-tick "
                                       "recording is off then). 0, or the tick rate and up: every tick");
            if (kit::InputFloat("inputfps", &inputFps, 0.f, "%.0f") && inputFps >= 0.f) {
                upd.m_inputFps = inputFps;
                Mod::get()->setSavedValue<double>("feat_input_fps", upd.m_inputFps);
            }
            kit::RowEnd();
            kit::EndCard();

            kit::BeginCard("Frame pacing", "How many physics ticks run for each drawn frame");
            int pacing = upd.m_realTime ? 0 : upd.m_dynamicUpr ? 2 : 1;
            const char* pacings[] = {"Real time", "Fixed", "Dynamic"};
            if (kit::ChoiceRow("Pacing", nullptr, &pacing, pacings, 3)) {
                upd.m_realTime = pacing == 0;
                upd.m_dynamicUpr = pacing == 2;
                Mod::get()->setSavedValue<bool>("updater_real_time", upd.m_realTime);
                Mod::get()->setSavedValue<bool>("updater_dynamic_upr", upd.m_dynamicUpr);
            }
            if (pacing == 1) {
                int upr = static_cast<int>(upd.m_maxUPR);
                if (kit::SliderRow("Ticks per frame, at most", nullptr, &upr, 1, 60)) {
                    upd.m_maxUPR = static_cast<uint32_t>(upr);
                    Mod::get()->setSavedValue<int>("updater_max_upr", upr);
                }
                // Silicate's Use Visual Updates (GucciUpdater::visualUpdateFactor),
                // on by default since 2026-11-01 (GitHub issue #30). Saved
                // through its own setter: a missing key is on, so an off is
                // written outright (GucciUpdater::saveVisualUpdates). The hint
                // says where to keep GD's FPS: a player at 5180 TPS with GD's
                // FPS box at the tick rate got x1 and ran at about 0.15x.
                if (kit::SwitchRow("Scale with the tick rate",
                                   "On by default. Multiplies the limit above by the tick rate over GD's FPS setting "
                                   "(x4 at 240 TPS and 60 FPS). Keep GD's FPS at your monitor's refresh rate: "
                                   "at or above the tick rate it multiplies by 1, and a high tick rate runs slow",
                                   &upd.m_useVisualUpdates))
                    GucciUpdater::saveVisualUpdates(upd.m_useVisualUpdates);
            } else if (pacing == 2) {
                float fps = static_cast<float>(upd.m_fpsTarget);
                if (kit::SliderRow("Target FPS", "Measures how long a tick takes and aims for this frame rate", &fps, 30.f,
                                   360.f, "%.0f")) {
                    upd.m_fpsTarget = fps;
                    Mod::get()->setSavedValue<double>("updater_fps_target", upd.m_fpsTarget);
                }
            }
            kit::EndCard();

            pages::autoclickerCard();

            // The engine has saved, loaded and deleted these all along
            // (presets/ in the save folder); the menu lost its way to them in -bz.
            kit::BeginCard("Presets", "Save the engine settings under a name, and load them back");
            static std::string s_presetName;
            static bool s_presetFailed = false;
            // A name the file system can't take was saved nowhere and quietly
            // gone after a restart (polish item 94).
            bool const badName = s_presetName.find_first_of("\\/:*?\"<>|") != std::string::npos;
            kit::RowBegin("Name", badName ? "Give it a name without \\ / : * ? \" < > |" : nullptr);
            float const saveW = ImGui::CalcTextSize("Save").x + ImGui::GetStyle().FramePadding.x * 2.f;
            if (kit::InputText("presetname", &s_presetName, "preset name", 0,
                               std::max(60.f, kit::Avail() - saveW - ImGui::GetStyle().ItemSpacing.x)))
                s_presetFailed = false;
            ImGui::SameLine();
            ImGui::BeginDisabled(s_presetName.empty() || badName);
            if (kit::Button("Save", Tone::Accent))
                s_presetFailed = !gb->saveBotSettingsPreset(s_presetName);
            ImGui::EndDisabled();
            kit::RowEnd();
            if (s_presetFailed)
                kit::Note("Couldn't save it.", Tone::Warn);
            std::string toDelete;
            for (auto const& p : gb->settingsPresets) {
                ImGui::PushID(p.name.c_str());
                kit::RowBegin(p.name.c_str(), fmt::format("{:.0f} TPS{}{}", p.tps, p.lockDelta ? ", lock delta" : "",
                                                          p.noclip ? ", noclip" : "")
                                                  .c_str());
                if (kit::Button("Load"))
                    gb->loadBotSettingsPreset(p.name);
                ImGui::SameLine();
                if (kit::Button("Delete", Tone::Bad))
                    toDelete = p.name;
                kit::RowEnd();
                ImGui::PopID();
            }
            if (gb->settingsPresets.empty())
                kit::Hint("No presets saved yet.");
            if (!toDelete.empty())
                gb->deleteBotSettingsPreset(toDelete);
            kit::EndCard();
        }

        // GucciBot's own search. Until 2026-10-03 only Assistant Access could
        // start it; the menu's Start always ran Absense.
        void classicPathfinder() {
            auto* pf = Pathfinder::get();
            if (!pf->active) {
                ImGui::BeginDisabled(!PlayLayer::get() || legit::on());  // a pathfinder run is a cheat
                if (kit::Button("Start", Tone::Accent, -1.f))
                    pf->begin();
                ImGui::EndDisabled();
            } else if (kit::Button("Stop", Tone::Bad, -1.f)) {
                pf->cancel();
            }
            if (pf->active || pf->runs > 0) {
                kit::Progress(pf->bestPct / 100.f, fmt::format("best {:.1f}%", pf->bestPct).c_str());
                kit::Hint(fmt::format("{}  |  {} runs", pf->stage, pf->runs).c_str());
                // What the search is doing, all of it tracked already
                // (analysis/pathfinder.hpp), none of it shown until now.
                kit::Hint(fmt::format("depth {}  |  best tick {}  |  decision points {}  |  look-back {} ticks",
                                      pf->depth, pf->bestFrame, pf->lastPointCount, pf->lastLookback)
                              .c_str());
                kit::Hint(fmt::format("probes {} ({} couldn't run)  |  ticks that mattered {}  |  held back {} ({} used)",
                                      pf->probeRuns, pf->probeFails, pf->agencyFramesSeen, pf->deferredCramped,
                                      pf->deferredReplayed)
                              .c_str());
            }
            if (pf->hasResult)
                kit::Note(pf->lastResultSuccess ? fmt::format("Solved, saved as {}", pf->savedAs).c_str()
                                                : "Gave up without a solution.",
                          pf->lastResultSuccess ? Tone::Good : Tone::Muted);

            kit::Section("Settings");
            bool changed = false;
            changed |= kit::SliderRow("Look-back", "How far back from a death to try clicks", &pf->windowFrames, 5, 240,
                                      "%d ticks");
            changed |= kit::SliderRow("Restore points", "Ticks between saved restore points", &pf->checkpointInterval, 1, 60,
                                      "every %d");
            changed |= kit::SliderRow("Minimum progress", "Ticks a try must gain to count", &pf->minProgressFrames, 1, 240,
                                      "%d ticks");
            kit::RowBegin("Give up after", "Runs in total");
            if (kit::InputInt("maxruns", &pf->maxRuns, 1000)) {
                pf->maxRuns = std::clamp(pf->maxRuns, 100, 1000000);
                changed = true;
            }
            kit::RowEnd();
            changed |= kit::SwitchRow("Hide the search", "Covers the level while it searches, with its progress and "
                                                         "Cancel. Off: a small box in the corner, and the level shows",
                                      &pf->hideSearch);
            if (changed)
                pf->saveSettings();
            kit::SwitchRow("Agency map", "During a search (with Hide the search off), shows which ticks an input "
                                         "could actually change",
                           &GucciEngine::get()->pfAgencyDebug);
        }

        // Clicks a person could make (2026-12-29), the same rows for the AI and
        // the Search. A run takes them when it starts.
        void clickRows() {
            auto* const mod = geode::Mod::get();
            auto now = clicks::saved();
            if (kit::SwitchRow("Click like a person",
                               "Off by default. The route only uses clicks a person could make. Harder levels can "
                               "take longer, and a few can't be done like this. Takes effect when a run starts",
                               &now.on))
                mod->setSavedValue(clicks::kSwitch, now.on);
            if (!now.on) return;
            if (kit::SliderRow("Clicks a second", "The most it may click in any one second", &now.perSecond, 3, 20))
                mod->setSavedValue(clicks::kPerSecond, now.perSecond);
            if (kit::SliderRow("Shortest click", "No press, and no pause between two, is shorter than this",
                               &now.shortestMs, 5, 60, "%d ms"))
                mod->setSavedValue(clicks::kShortest, now.shortestMs);
        }

        // The AI pilot (stage D of the AI build, 2026-11-02): trained networks
        // play and practice the level in its own session of GD's physics. It
        // never touches the old search below. GucciBot (2026-11-19): a network
        // ships with the mod (ai/pilot.cpp findWeights), so Start works without
        // training anything, and the page says plainly how weak it is.
        std::string g_aiError;  // why the last Start was refused

        void aiPathfinder() {
            namespace pilot = gucci::ai::pilot;
            auto const& live = pilot::live();
            bool running = false;
            matjson::Value st;
            if (live.job) {
                try {
                    st = gucci::ai::job::status(live.job);
                    auto const state = st["state"].asString().unwrapOr("");
                    running = state == "queued" || state == "running";
                } catch (...) {
                }
            }
            bool const ready = pilot::ready();
            int attempts = std::clamp(geode::Mod::get()->getSavedValue<int>("pf_ai_max_attempts", 50000), 1, 1000000);
            int seconds = std::clamp(geode::Mod::get()->getSavedValue<int>("pf_ai_max_seconds", 300), 10, 3600);
            bool practice = pilot::practiceOn();
            // Start comes first, in the same place for every engine, and the
            // settings after it (Nigel, 2026-12-25: it was "in a random spot").
            if (!running) {
                ImGui::BeginDisabled(!PlayLayer::get() || !ready || legit::on());  // a pathfinder run is a cheat
                if (kit::Button("Start", Tone::Accent, -1.f)) {
                    pilot::PlayOptions o;
                    o.maxAttempts = attempts;
                    o.maxSeconds = seconds;
                    o.practice = practice;
                    o.levelNet = false;  // picked under AI base instead
                    if (auto const c = clicks::saved(); c.on) {
                        o.clicksPerSecond = c.perSecond;
                        o.shortestClickMs = c.shortestMs;
                    }
                    std::string why;
                    auto job = pilot::makePlay(o, why);
                    if (job) {
                        g_aiError.clear();
                        pilot::setLiveJob(gucci::ai::job::submit(std::move(job)));
                    } else {
                        g_aiError = why;
                    }
                }
                ImGui::EndDisabled();
            } else if (kit::Button("Stop", Tone::Bad, -1.f)) {
                gucci::ai::job::cancel(live.job);
            }
            if (!ready) kit::Note(pilot::weightsLine().c_str(), Tone::Warn);
            if (!g_aiError.empty()) kit::Note(g_aiError.c_str(), Tone::Warn);
            if (live.job && (running || live.attempts > 0)) {
                kit::Progress(live.bestPercent / 100.f, fmt::format("best {:.1f}%", live.bestPercent).c_str());
                if (!st.isNull()) kit::Hint(st["progress"].asString().unwrapOr("").c_str());
            }
            // The run's macro, with its own button: Saved macros was the only
            // way to it, and the line saying so scrolled by among the deaths.
            if (!running && !live.savedAs.empty()) {
                kit::Note(fmt::format("{} is saved as the macro \"{}\".",
                                      live.savedFinished ? "The finished run" : "The furthest run", live.savedAs)
                              .c_str(),
                          Tone::Good);
                char const* const lock = pages::macroLoadLock();
                kit::RowBegin("Its macro", "Then set Mode to Play on the Macro page and restart the level to watch it");
                ImGui::BeginDisabled(GucciEngine::get()->isRecording() || lock);
                if (kit::Button("Load", Tone::Accent, -1.f)) loadMacroByName(live.savedAs, live.savedExt);
                ImGui::EndDisabled();
                kit::RowEnd();
            }
            kit::Hint("An early AI: a small network, trained on human play, decides each click. It's weak and beats "
                      "very few levels. Practice (below, on by default) keeps it trying a level. To get a level done, "
                      "use Search: it's much stronger.");

            kit::Section("Settings");
            pages::aiBaseRows(running);
            clickRows();
            if (kit::SliderRow("Attempts", "It stops after this many tries", &attempts, 100, 500000))
                geode::Mod::get()->setSavedValue("pf_ai_max_attempts", attempts);
            if (kit::SliderRow("Time limit", "It stops after this long", &seconds, 10, 3600, "%d s"))
                geode::Mod::get()->setSavedValue("pf_ai_max_seconds", seconds);
            // 2026-11-19: was "Old practice rules", "For comparison only",
            // named for what it does now that it's the way the built-in AI
            // finishes a level. Build -h (Nigel's call): on by default, under a
            // new saved key (pilot::practiceOn), since the old one
            // (pf_ai_old_practice) holds the off Geode wrote into the save.
            if (kit::SwitchRow("Practice", "On by default. After each death, hand-written rules change the decision "
                               "most likely to be the mistake and try again from just before it, keeping what gets "
                               "further. Off: the AI plays alone, and self-training runs",
                               &practice))
                pilot::setPracticeOn(practice);
            kit::Hint(practice ? "Now: the AI plays, and after each death Practice changes one of its decisions and "
                                 "tries again from just before it."
                               : "Now: the AI plays alone. Attempt 1 is its best guess; each later attempt starts "
                                 "over and lets it try its own less likely choices.");
            kit::Hint(practice ? "Self-training runs only with Practice off, when the AI plays alone."
                               : "Self-training: each time it gets further, it trains its network on that run, and keeps "
                                 "it for this level when its best guess then gets further too (slow; it learns one "
                                 "level at a time). Pick it as the AI base to start from it next time.");
            if (!live.lines.empty()) {
                kit::Section("What it did");
                for (auto const& line : live.lines)
                    kit::Hint(line.c_str());
            }
        }

        std::string g_speedTest;  // the last speed test's result (step R0 of AI_PATHFINDER_PLAN.md)
        std::string g_legText;    // the last "find a way to the next gate" (step R3)

        void pagePathfinderMain();

        // The Pathfinder page: the Pathfinder's own card, then its queue
        // (tools/queue.hpp, Juice's idea).
        void pagePathfinder() {
            pagePathfinderMain();
            pages::pathfinderQueueCard();
        }

        void pagePathfinderMain() {
#if !GB_WORLD_RUNS
            // GucciBot (2026-11-15): the Pathfinder runs here too, without the
            // trigger model (absense/world reads GD's Windows memory layout).
            kit::Note("Untested on this platform. No trigger model here: the Pathfinder can't see what move and rotate triggers "
                      "will do next, so levels that use them fail more often than on Windows. Search tries "
                      "inputs in a copy of the game's physics; it isn't a learned AI. The AI engine was trained "
                      "with the trigger model on, so expect it to play worse here: treat it as a preview.",
                      Tone::Warn);
#elif GB_GEODE6
            // GucciBot (2026-12-22): the trigger model runs on GD 2.2091 too now,
            // so the page is back; the same kind of line as Calculate's.
            kit::Note("The Pathfinder is new on GD 2.2091: it has been checked mostly on GD 2.2081 so far.",
                      Tone::Warn);
#endif
            kit::BeginCard("Pathfinder", "Finds a way through the level on its own.");
            // Not switched while one runs: that hid the running engine's Stop
            // and showed another engine's Start, so two could run at once.
            bool const anyRun = absense::isRunning() || absense::startPending() || Pathfinder::get()->active ||
                                aiRunning();
            int brain = gucci::ai::pilot::engineAi() ? 0 : 1;
            // 2026-11-19 (build -h, Nigel's call): "Search (old)" became just
            // "Search"; the saved value behind it (pf_engine_ai) is the same.
            const char* brains[] = {"AI", "Search"};
            ImGui::BeginDisabled(anyRun);
            if (kit::ChoiceRow("Engine",
                               anyRun ? "Stop the run first"
                                      : "AI: an early, weak AI; a small trained network decides each click. Search: "
                                        "the searches from before the AI, and much stronger",
                               &brain, brains, 2))
                gucci::ai::pilot::setEngineAi(brain == 0);
            ImGui::EndDisabled();
            if (brain == 0) {
                aiPathfinder();
                kit::EndCard();
                return;
            }
            int engine = absense::classicSelected() ? 1 : 0;
            const char* engines[] = {"Absense", "Classic"};
            std::string const engineHint =
                branded("Absense: Absent's planner, the default. Classic: GucciBot's own search");
            ImGui::BeginDisabled(anyRun);
            if (kit::ChoiceRow("Search", anyRun ? "Stop the run first" : engineHint.c_str(), &engine, engines, 2))
                absense::selectClassic(engine == 1);
            ImGui::EndDisabled();
            if (engine == 1) {
                classicPathfinder();
                kit::EndCard();
                return;
            }
            bool fromStart = absense::startFromBeginning();
            auto const s = absense::status();
            if (!s.running && !absense::startPending()) {
                ImGui::BeginDisabled(!PlayLayer::get() || legit::on());  // a pathfinder run is a cheat
                if (kit::Button(fromStart ? "Start" : "Take over from here", Tone::Accent, -1.f))
                    absense::requestStart(fromStart);
                ImGui::EndDisabled();
            } else if (kit::Button("Stop", Tone::Bad, -1.f)) {
                absense::stopPathfinder();
            }
            if (s.running || s.bestProgress > 0.f) {
                kit::Progress(s.bestProgress, fmt::format("best {:.1f}%", s.bestProgress * 100.f).c_str());
                kit::Hint(fmt::format("{}  |  {} decisions, {} times back, {:.0f} s", s.phase, s.decisions, s.backtracks, s.seconds).c_str());
            }
            if (!s.message.empty())
                kit::Note(s.message.c_str(), Tone::Muted);

            kit::Section("Settings");
            if (kit::SwitchRow("Start from the beginning",
                               "Off, it takes over where you are. In a recording its clicks go after yours, and Stop "
                               "gives the level back to you",
                               &fromStart))
                absense::setStartFromBeginning(fromStart);
            // Off / Route ideas (step R4) / Route drives (docs/ROUTE_ENGINE_PLAN.md
            // step 5), saved with the mod.
            int guided = std::clamp(absense::routeGuidance(), 0, 2);
            const char* guidance[] = {"Off", "Route ideas", "Route drives"};
            if (kit::ChoiceRow("Follow the planned route",
                               "Route ideas: each decision also tries the way physics finds to the planned route's "
                               "next gate. Route drives: each decision aims at the planned route's next gate and "
                               "plays the way physics finds into it. Off: the pathfinder as it was",
                               &guided, guidance, 3))
                absense::setRouteGuidance(guided);
            clickRows();
            // GucciBot (2026-10-23): first a test switch for The Nightmare's
            // 75% stall; on by default since 2026-11-01 (absense::
            // exactStartFlags, saved with the mod). A search takes it when it
            // starts (Trajectory::useStartExact).
            bool exactFlags = absense::exactStartFlags();
            if (kit::SwitchRow("Exact start flags",
                               "On by default. When the pathfinder tries again from an earlier moment, each portal, "
                               "orb, pad and trigger counts as used or not exactly as the game had it at that moment. "
                               "Off: it guesses from where the player was, and everything ahead counts as unused. "
                               "Takes effect when a search starts",
                               &exactFlags))
                absense::setExactStartFlags(exactFlags);
            // GucciBot (2026-10-23): off, every search is cold.
            bool remember = absense::rememberSolutions();
            if (kit::SwitchRow("Remember solutions",
                               "Off by default: every search is cold, using nothing from earlier runs of this level. "
                               "On: what got past a spot before is tried first, and new ways past are saved for next "
                               "time. Takes effect when a search starts",
                               &remember))
                absense::setRememberSolutions(remember);
            // GucciBot (2026-11-15, the vsearch lane): on by default; only
            // draws, never changes what is decided (absense/glue.hpp).
            bool showSearch = absense::searchShown();
            if (kit::SwitchRow("Show the search",
                               "On by default. While the game waits for a decision, shows the paths it is trying "
                               "(faint), the best one so far (bright) and a line in the corner saying how it's going. "
                               "Only shows what it does: it decides the same either way",
                               &showSearch))
                absense::setSearchShown(showSearch);
            // GucciBot (2026-11-16, rotate lane): rotate triggers in the
            // trigger model (absense/world/rotate.hpp), off by default and
            // saved with the mod (Nigel: shipped off, but not hidden). A
            // search takes it when it starts; not switched during a run.
            bool rotate = absense::rotateTriggers();
            ImGui::BeginDisabled(anyRun || !GB_WORLD_RUNS);
            if (kit::SwitchRow("Rotate triggers (experimental)",
                               "Off by default. On: the search's copy of the game turns rotating blocks exactly like "
                               "the game does. On some levels this makes the search slower or sends it another way "
                               "(Slaughterhouse took longer with it on). Works where the trigger model runs: Windows "
                               "only for now. Takes effect when a search starts",
                               &rotate))
                absense::setRotateTriggers(rotate);
            ImGui::EndDisabled();
            kit::Section("Tools");
            // How fast the simulation runs from here: the first numbers the AI
            // pathfinder plan needs (step R0). Run outside the menu's drawing.
            kit::RowBegin("Speed test", "How fast the simulator runs from here (also written to the game's log)");
            ImGui::BeginDisabled(!PlayLayer::get() || s.running || absense::startPending());
            if (kit::Button("Measure", Tone::Muted, -1.f)) {
                g_speedTest = "Measuring...";
                geode::queueInMainThread([] {
                    auto r = absense::benchmark(2000, 200);
                    if (r.contains("error")) {
                        g_speedTest = "Speed test: " + r["error"].asString().unwrapOr("failed");
                        return;
                    }
                    g_speedTest = fmt::format(
                        "{:.0f} simulated ticks a second | a saved state: {:.0f} us to save, {:.0f} us to restore, about {} KB",
                        r["ticks_per_second"].asDouble().unwrapOr(0.0), r["us_per_snapshot_save"].asDouble().unwrapOr(0.0),
                        r["us_per_snapshot_restore"].asDouble().unwrapOr(0.0),
                        r["snapshot_bytes_roughly"].asInt().unwrapOr(0) / 1024);
                });
            }
            ImGui::EndDisabled();
            kit::RowEnd();
            if (!g_speedTest.empty())
                kit::Hint(g_speedTest.c_str());
            // Step R1: the AI pathfinder's map of the whole level, drawn over it.
            std::optional<kit::LegitGate> drawings(std::in_place);  // the map, the route and the next gate
            bool showMap = absense::levelMapShown();
            if (kit::SwitchRow("Show the level map",
                               "The AI pathfinder's map: gaps the player fits through (green), parts that move "
                               "(yellow), choices (lines), and red where it can't follow",
                               &showMap))
                absense::showLevelMap(showMap);
            if (showMap && PlayLayer::get()) {
                auto const map = absense::levelMapSummary();
                if (!map.empty())
                    kit::Hint(map.c_str());
            }
            // Step R2: the route it would take through the whole level.
            bool showRoute = absense::routeShown();
            if (kit::SwitchRow("Show the planned route",
                               "The way through the whole level it would take, from where you are (gold; red where "
                               "the map doubts it, white for the next best)",
                               &showRoute))
                absense::showRoute(showRoute);
            if (showRoute && PlayLayer::get()) {
                auto const route = absense::routeSummary();
                if (!route.empty())
                    kit::Hint(route.c_str());
            }
            // Step R3: the physics map, from here to the route's next gate.
            kit::RowBegin("Next gate", "Tries every way the button can go from here to the planned route's next gate "
                                       "(the game waits a few seconds)");
            ImGui::BeginDisabled(!PlayLayer::get() || s.running || absense::startPending());
            if (kit::Button("Find a way", Tone::Muted, -1.f)) {
                g_legText = "Searching...";
                geode::queueInMainThread([] {
                    auto r = absense::routeLeg(0.0f, 1.0f, 0.0f, 2400, 192, false, 3000.0);
                    if (r.contains("error")) {
                        g_legText = "Next gate: " + r["error"].asString().unwrapOr("failed");
                        return;
                    }
                    auto const outcome = r["outcome"].asString().unwrapOr("");
                    auto const ticks = r["ticks"].asInt().unwrapOr(0);
                    auto const steps = r["simulated_ticks"].asInt().unwrapOr(0);
                    auto const ms = r["ms"].asDouble().unwrapOr(0.0);
                    if (outcome == "found")
                        g_legText = fmt::format("Found a way to the next gate in {} ticks ({} ticks simulated, {:.0f} ms)",
                                                ticks, steps, ms);
                    else if (outcome == "impossible")
                        g_legText = fmt::format("No way into that gap from here: every move it offers was tried ({:.0f} ms)", ms);
                    else if (outcome == "not_found")
                        g_legText = fmt::format("No way found into that gap from here (similar states were merged, so not a "
                                                "proof; {:.0f} ms)", ms);
                    else
                        g_legText = fmt::format("Ran out of room or time after {} ticks ({:.0f} ms)", ticks, ms);
                });
            }
            ImGui::EndDisabled();
            kit::RowEnd();
            drawings.reset();
            if (!g_legText.empty())
                kit::Hint(g_legText.c_str());
            kit::EndCard();
        }

        // ---- render presets: every render_* setting, saved under a name
        // (render_presets/<name>.json in the mod's config folder). The file
        // name of the next render stays out: it is per render, not a setup.

        std::filesystem::path renderPresetsDir() {
            return gucci::stdPath(Mod::get()->getConfigDir()) / "render_presets";
        }

        // GucciBot (2026-12-22): names through tools/preset_files.hpp. A file
        // whose name this PC's code page can't spell closed the game here.
        std::vector<presetfiles::Preset> renderPresets() {
            auto out = presetfiles::in(renderPresetsDir());
            std::sort(out.begin(), out.end(), [](auto const& a, auto const& b) { return a.name < b.name; });
            return out;
        }

        std::string saveRenderPreset(std::string const& name) {
            if (name.empty() || name.find_first_of("\\/:*?\"<>|") != std::string::npos)
                return "Give it a name without \\ / : * ? \" < > |";
            auto preset = matjson::Value::object();
            for (auto const& v : Mod::get()->getSaveContainer()) {
                auto const key = v.getKey();
                if (key && key->rfind("render_", 0) == 0 && *key != "render_name")
                    preset.set(*key, v);
            }
            std::error_code ec;
            std::filesystem::create_directories(renderPresetsDir(), ec);
            auto const written =
                geode::utils::file::writeStringSafe(presetfiles::fileOf(renderPresetsDir(), name), preset.dump());
            return written ? "" : fmt::format("Couldn't save it: {}", written.unwrapErr());
        }

        std::string loadRenderPreset(presetfiles::Preset const& preset) {
            auto const& name = preset.name;
            auto const text = geode::utils::file::readString(preset.file);
            if (!text)
                return fmt::format("Couldn't read it: {}", text.unwrapErr());
            // A file a player can drop in the folder: checked before matjson
            // reads it (json_parse.hpp).
            auto const parsed = gucci::jsonguard::parse(*text);
            if (!parsed || !parsed.unwrap().isObject())
                return "That preset file isn't valid.";
            // A preset holds the 40 or so render settings. One with far more is
            // refused before any is set: setting each one looks through every
            // saved setting, and each stays in saved.json, so a file of
            // hundreds of thousands would freeze the game (found by a review).
            constexpr std::size_t kMaxPresetKeys = 1000;
            std::size_t renderKeys = 0;
            for (auto const& v : parsed.unwrap()) {
                auto const key = v.getKey();
                if (!key || key->rfind("render_", 0) != 0)
                    continue;
                renderKeys++;
                // Its text must be UTF-8 too: the output folder becomes a
                // path when a render starts, and on Windows a path made from
                // anything else throws and closes the game (tools/utf8.hpp).
                if (v.isString() && !gucci::utf8::valid(v.asString().unwrapOr("")))
                    return "That preset file isn't valid.";
            }
            if (renderKeys > kMaxPresetKeys)
                return "That preset file isn't valid.";
            auto& saved = Mod::get()->getSaveContainer();
            std::string kept;
            for (auto const& v : parsed.unwrap()) {
                auto const key = v.getKey();
                if (!key || key->rfind("render_", 0) != 0 || *key == "render_name")
                    continue;
                // GucciBot (2026-12-22): a preset someone shared can't make the
                // PC contact another computer. Opening \\host\share tells that
                // computer the player's IP address and can hand it a hash of
                // their Windows password (tools/band_path.hpp has the rules). A
                // network folder typed in the box below is the player's own,
                // and works.
                if (bandpath::presetReachesOut(*key, v.asString().unwrapOr(""))) {
                    char const* const box = *key == "render_output_folder" ? "Folder"
                                            : *key == "render_video_args"  ? "Extra FFmpeg options"
                                            : *key == "render_intro_font"  ? "Font"
                                                                           : "text";
                    kept += (kept.empty() ? "" : ", ") + std::string(box);
                    continue;
                }
                saved.set(*key, v);
            }
            return kept.empty() ? ""
                                : fmt::format("Loaded \"{}\", but left these as they were: {}. In a preset from "
                                              "someone else, they could reach another computer.",
                                              name, kept);
        }

        // One press for a showcase render (Nigel's TCBot setup, 2026-11-15,
        // made bit-exact 2026-11-25). 8K at 60, lossless RGB: libx264rgb at
        // -qp 0 takes rgb24, the game's own pixels, so nothing converts them
        // to YUV and every pixel is what the game drew ("lossless gotta
        // lossless", Nigel). It was yuv444p at qp 0, lossless only after the
        // RGB-to-YUV step, which rounds. The stream is tagged RGB, full range
        // (renderer.cpp). -preset ultrafast, FLAC, the music at full and the
        // level's own sounds (its SFX triggers) but not the game's, nothing
        // after the end.
        //
        // -threads is this PC's thread count, as he sets it in TCBot: the
        // setup he knows works at 8K. Left out, x264 would pick 1.5 times as
        // many (its "auto"), and at 8K 4:4:4 each frame x264 keeps in flight
        // is about 100 MB of memory, for little gain at ultrafast.
        void applyShowcasePreset() {
            auto* mod = Mod::get();
            unsigned const threads = std::max(1u, std::thread::hardware_concurrency());
            mod->setSavedValue<int64_t>("render_width", 7680);
            mod->setSavedValue<int64_t>("render_height", 4320);
            mod->setSavedValue<int64_t>("render_fps", 60);
            mod->setSavedValue<std::string>("render_codec", "libx264rgb");
            mod->setSavedValue<std::string>("render_pix_fmt", "rgb24");
            mod->setSavedValue<std::string>("render_video_args",
                                            fmt::format("-preset ultrafast -qp 0 -threads {}", threads));
            // His bitrate box and fades too (Nigel, 2026-12-22: "off, make it
            // just like mine"): 0, and none. The fades were left as they were,
            // 1.5 seconds each unless changed. -qp 0 decides the quality
            // whatever the bitrate says.
            mod->setSavedValue<std::string>("render_bitrate", "0");
            mod->setSavedValue<double>("render_fade_in", 0.0);
            mod->setSavedValue<double>("render_fade_out", 0.0);
            // .mp4 since 2026-11-20 (Nigel); it was .mkv. FLAC in MP4 needs the
            // muxer's experimental flag, which the renderer sets for that pair.
            mod->setSavedValue<std::string>("render_file_extension", ".mp4");
            mod->setSavedValue("render_include_audio", true);
            mod->setSavedValue<std::string>("render_audio_codec", "flac");
            mod->setSavedValue<double>("render_music_volume", 1.0);
            mod->setSavedValue<double>("render_sfx_volume", 0.0);
            mod->setSavedValue<double>("render_trigger_sfx_volume", 1.0);
            mod->setSavedValue<std::string>("render_seconds_after", "0");
        }

        // "Basic" (Nigel, 2026-11-20): his everyday render setup, with the
        // bitrate at 0 so x264 picks the quality itself (its default, CRF 23).
        // The same keys as Showcase, so one replaces the other cleanly.
        void applyBasicPreset() {
            auto* mod = Mod::get();
            mod->setSavedValue<int64_t>("render_width", 1920);
            mod->setSavedValue<int64_t>("render_height", 1080);
            mod->setSavedValue<int64_t>("render_fps", 60);
            mod->setSavedValue<std::string>("render_codec", "libx264");
            mod->setSavedValue<std::string>("render_pix_fmt", "yuv420p");
            mod->setSavedValue<std::string>("render_video_args", "");
            mod->setSavedValue<std::string>("render_bitrate", "0");
            mod->setSavedValue<double>("render_fade_in", 0.0);
            mod->setSavedValue<double>("render_fade_out", 0.0);
            mod->setSavedValue<std::string>("render_file_extension", ".mp4");
            mod->setSavedValue("render_include_audio", true);
            mod->setSavedValue<std::string>("render_audio_codec", "aac");
            mod->setSavedValue<double>("render_music_volume", 1.0);
            mod->setSavedValue<double>("render_sfx_volume", 0.0);
            mod->setSavedValue<double>("render_trigger_sfx_volume", 1.0);
            mod->setSavedValue<std::string>("render_seconds_after", "0");
        }

        void renderPresetsCard() {
            static std::string s_name;
            static std::string s_note;
            static std::filesystem::path s_confirmDelete;
            kit::BeginCard("Presets", "Every render setting at once, saved under a name.");
            if (kit::Button("Showcase: 8K60 lossless", Tone::Accent)) {
                applyShowcasePreset();
                s_note = "Showcase set: 7680x4320 at 60, lossless RGB x264 (libx264rgb, rgb24, ultrafast): the game's "
                         "own pixels, bit for bit. FLAC in MP4, the music and the level's own sounds, no fades, "
                         "nothing after the end. It's slow, and the files are big.";
            }
            if (kit::Button("Basic: 1080p60")) {
                applyBasicPreset();
                s_note = "Basic set: 1920x1080 at 60, x264 in yuv420p with the bitrate at 0 (x264 picks the quality), "
                         "AAC in MP4, the music and the level's own sounds, no fades, nothing after the end.";
            }
            kit::RowBegin("Save as", nullptr);
            kit::InputText("presetname", &s_name, "preset name");
            kit::RowEnd();
            if (kit::Button("Save the current settings")) {
                std::string const name = s_name;
                auto const why = saveRenderPreset(name);
                s_note = why.empty() ? fmt::format("Saved \"{}\".", name) : why;
            }
            for (auto const& p : renderPresets()) {
                ImGui::PushID(pathToString(p.file.filename()).c_str());
                kit::RowBegin(p.name.c_str(), nullptr);
                if (kit::Button("Load")) {
                    auto const why = loadRenderPreset(p);
                    s_note = why.empty() ? fmt::format("Loaded \"{}\".", p.name) : why;
                }
                ImGui::SameLine();
                if (s_confirmDelete != p.file) {
                    if (kit::Button("Delete", Tone::Bad))
                        s_confirmDelete = p.file;
                } else if (kit::Button("Really?", Tone::Bad)) {
                    std::error_code ec;
                    std::filesystem::remove(p.file, ec);
                    s_confirmDelete.clear();
                    s_note = fmt::format("Deleted \"{}\".", p.name);
                }
                kit::RowEnd();
                ImGui::PopID();
            }
            if (!s_note.empty())
                kit::Hint(s_note.c_str());
            kit::EndCard();
        }

        // ---- the Render page's rows that Compact Mode's Render tab has too

        void renderPlatformNote() {
#if !GB_FFMPEG
            kit::Note("Rendering is Windows and Mac only for now: GucciBot doesn't ship FFmpeg for phones yet.",
                      Tone::Warn);
#endif
        }

        // Start and stop, and why a render can't run: the Render card's.
        // `compact`: shorter words on the buttons, since Compact Mode's window
        // is too narrow for the card's at the larger text sizes.
        void renderRunRows(bool compact) {
            auto* sl = SLRenderer::get();
            if (sl->isRecording()) {
                kit::Chip("Rendering", Tone::Bad);
                kit::Hint(fmt::format("{} frames written{}, {:.1f} s of the level so far",
                                      sl->renderedFrames(),
                                      sl->introInThisRender() ? " (the intro card's too)" : "",
                                      sl->getTime())
                              .c_str());
                if (kit::Button("Stop", Tone::Bad, -1.f))
                    sl->flushAndStop("the Stop button");
            } else if (sl->finishing()) {
                // GucciBot (2026-12-22): no Start buttons yet. A render can't
                // start before the last one's file is finished; pressed here,
                // they changed that file's settings under it and then said "A
                // render is already in progress".
                kit::Chip("Finishing the video", Tone::Accent);
                kit::Hint("Writing its last frames. You can start another render once it's done.");
            } else if (sl->m_startOnNextLevel) {
                kit::Chip("Waiting for a level", Tone::Accent);
                if (kit::Button("Cancel", Tone::Plain, -1.f))
                    sl->m_startOnNextLevel = false;
            } else if (auto* pl = PlayLayer::get()) {
                // Without FFmpeg a render can't start (the note below says
                // why), so its buttons are greyed out rather than pressable.
                ImGui::BeginDisabled(!sl->isFFmpegLoaded());
                if (kit::Button("Start", Tone::Accent, -1.f)) {
                    sl->loadSettingsFromGeode();
                    sl->queueStart();
                }
                // From frame 0 rather than wherever the attempt is: the level
                // goes back to its start (in practice mode too), then the render
                // starts on the next frame (startIfQueued, the drawScene hook).
                if (kit::Button(compact ? "From the beginning" : "Start from the beginning", Tone::Plain, -1.f)) {
                    sl->loadSettingsFromGeode();
                    pl->resetLevelFromStart();
                    sl->queueStart();
                }
                ImGui::EndDisabled();
            } else {
                ImGui::BeginDisabled(!sl->isFFmpegLoaded());
                if (kit::Button(compact ? "Render the next level" : "Render the next level I open", Tone::Accent, -1.f))
                    sl->m_startOnNextLevel = true;
                ImGui::EndDisabled();
            }
            if (!sl->isRecording() && !sl->m_lastError.empty())
                kit::Note(fmt::format("The last render didn't start: {}", sl->m_lastError).c_str(), Tone::Bad);
#if defined(GEODE_IS_WINDOWS)
            // Without FFmpeg nothing renders; the mod puts its files back in
            // this folder at launch when they go missing (main.cpp, on every
            // Windows build: GD 2.2081 and 2.2091 alike, so this is gated on
            // Windows, not on the engine).
            if (!sl->isFFmpegLoaded()) {
                kit::Note("FFmpeg isn't loaded, so nothing can render. Its files belong in the folder below; "
                          "restarting the game puts them back.",
                          Tone::Bad);
                if (kit::Button("Open the FFmpeg folder"))
                    geode::utils::file::openFolder(gucci::stdPath(Mod::get()->getPersistentDir()) / "libraries");
            }
#endif
#if defined(GEODE_IS_MACOS)
            // The same on a Mac, with macOS's own reason (render/ffmpeg.hpp).
            if (!sl->isFFmpegLoaded()) {
                std::string const& why = ffmpegLoadError();
                // A missing file comes back on a restart (main.cpp); a file
                // macOS refused doesn't, so that case asks for the log.
                char const* fix = ffmpegFilesMissing()
                                      ? "Its files belong in the folder below; restarting the game puts them back."
                                      : "Its files are in the folder below, but macOS wouldn't load them, so "
                                        "restarting won't help. Please report it with the newest Geode log.";
                kit::Note(fmt::format("FFmpeg isn't loaded, so nothing can render{}. {}",
                                      why.empty() ? std::string() : ": " + why, fix)
                              .c_str(),
                          Tone::Bad);
                if (kit::Button("Open the FFmpeg folder"))
                    geode::utils::file::openFolder(gucci::stdPath(Mod::get()->getPersistentDir()) / "libraries");
            }
#endif
        }

        void renderSizeRows() {
            auto* mod = Mod::get();
            int width = static_cast<int>(mod->getSavedValue<int64_t>("render_width", 1920));
            int height = static_cast<int>(mod->getSavedValue<int64_t>("render_height", 1080));
            int fps = static_cast<int>(mod->getSavedValue<int64_t>("render_fps", 60));
            kit::RowBegin("Width", nullptr);
            if (kit::InputInt("w", &width, 0) && width > 0)
                mod->setSavedValue<int64_t>("render_width", width);
            kit::RowEnd();
            kit::RowBegin("Height", nullptr);
            if (kit::InputInt("h", &height, 0) && height > 0)
                mod->setSavedValue<int64_t>("render_height", height);
            kit::RowEnd();
            kit::RowBegin("FPS", nullptr);
            if (kit::InputInt("fps", &fps, 0) && fps > 0)
                mod->setSavedValue<int64_t>("render_fps", fps);
            kit::RowEnd();
        }

        // A row of the Render page kept as a saved value. The renderer reads
        // these when a render starts (SLRenderer::loadSettingsFromGeode, which
        // loads the intro card's too), so a change applies from the next one.
        void saveSwitch(const char* label, const char* hint, const char* key, bool def) {
            auto* mod = Mod::get();
            bool v = mod->getSavedValue<bool>(key, def);
            if (kit::SwitchRow(label, hint, &v))
                mod->setSavedValue<bool>(key, v);
        }
        void saveText(const char* label, const char* hint, const char* key, const char* def, const char* placeholder) {
            auto* mod = Mod::get();
            std::string v = mod->getSavedValue<std::string>(key, def);
            kit::RowBegin(label, hint);
            if (kit::InputText(key, &v, placeholder))
                mod->setSavedValue<std::string>(key, v);
            kit::RowEnd();
        }

        void renderNameRow(bool hints) {
            saveText("File name", hints ? "Blank picks one for you" : nullptr, "render_name", "", "automatic");
        }
        void renderAudioRow() {
            saveSwitch("Include audio", nullptr, "render_include_audio", true);
        }

        void pageRender() {
            renderPlatformNote();
            auto* mod = Mod::get();
            kit::BeginCard("Render", "Records the level to a video with FFmpeg.");
            renderRunRows(false);
            kit::EndCard();

            renderPresetsCard();

            kit::BeginCard("Video", nullptr);
            renderSizeRows();
            // The rows below are saved values too, as saveSwitch's are.
            auto saveSeconds = [&](const char* label, const char* key, double def, float most) {
                float v = static_cast<float>(mod->getSavedValue<double>(key, def));
                if (kit::SliderRow(label, nullptr, &v, 0.f, most, "%.1f s"))
                    mod->setSavedValue<double>(key, v);
            };
            auto saveVolume = [&](const char* label, const char* key, const char* tip = nullptr) {
                float v = static_cast<float>(mod->getSavedValue<double>(key, 1.0)) * 100.f;
                if (kit::SliderRow(label, nullptr, &v, 0.f, 100.f, "%.0f%%"))
                    mod->setSavedValue<double>(key, v / 100.0);
                // Explained on hover, over the label or the slider (Nigel,
                // 2026-11-20: the two sound sliders weren't clear).
                kit::RowTooltip(tip);
            };
            // The renderer keeps these as text holding a whole number.
            auto saveWhole = [&](const char* label, const char* hint, const char* key, int def, int least, int most) {
                int v = geode::utils::numFromString<int>(mod->getSavedValue<std::string>(key, std::to_string(def)))
                            .unwrapOr(def);
                kit::RowBegin(label, hint);
                if (kit::InputInt(key, &v, 1))
                    mod->setSavedValue<std::string>(key, std::to_string(std::clamp(v, least, most)));
                kit::RowEnd();
            };

#if defined(GEODE_IS_MACOS)
            // The Mac's hardware encoders are VideoToolbox's (renderer.cpp
            // getDefaultCodec); the default is the H.264 one.
            saveText("Codec",
                     "Blank uses the Mac's hardware encoder, h264_videotoolbox. hevc_videotoolbox (H.265) and libx264 "
                     "work too",
                     "render_codec", "", "auto");
#else
            saveText("Codec", "Blank uses the default", "render_codec", "", "auto");
#endif
            {
                // Read when a render starts (renderer.cpp): a format the codec
                // doesn't take falls back to the first one it does.
                // yuv444p keeps full-size color; rgb24 keeps the game's own
                // pixels (Showcase uses it, with libx264rgb at qp 0).
                static const char* const kPixFmts[] = {"Auto", "yuv420p", "yuv444p", "nv12", "rgb0", "rgb24"};
                static const char* const kPixKeys[] = {"auto", "yuv420p", "yuv444p", "nv12", "rgb0", "rgb24"};
                constexpr int kPixCount = (int)(sizeof(kPixKeys) / sizeof(kPixKeys[0]));
                std::string const cur = mod->getSavedValue<std::string>("render_pix_fmt", "auto");
                int idx = 0;
                for (int i = 0; i < kPixCount; i++)
                    if (cur == kPixKeys[i])
                        idx = i;
                if (kit::ChoiceRow("Pixel format", "Auto takes the first one the codec supports", &idx, kPixFmts,
                                   kPixCount))
                    mod->setSavedValue<std::string>("render_pix_fmt", kPixKeys[idx]);
            }
            // 0 (2026-11-20, Nigel): no bitrate, so the encoder picks the
            // quality itself (x264: its default, CRF 23). -qp or -crf in the
            // extra options win over any bitrate.
            saveWhole("Bitrate (Mbps)", "0 lets the encoder pick the quality", "render_bitrate", 30, 0, 1000);
            saveText("File type", nullptr, "render_file_extension", ".mp4", ".mp4");
            // The encoder's own options, as -name value pairs (renderer.cpp
            // parseArgs). An -vf filter is skipped with a log line: there is
            // no filter graph, and the colors are BT.709 already.
            saveText("Extra FFmpeg options",
                     "Encoder options, like -preset ultrafast -qp 0. Filters (-vf) aren't needed: "
                     "colors are already converted to BT.709.",
                     "render_video_args", "", "");
            // No "Colour fix" switch: nothing read it, in Silicate either, and
            // the fix it names is always on (the colorspace shaders convert with
            // BT.709 coefficients into limited range, and the stream is tagged
            // BT.709).
            kit::EndCard();

            kit::BeginCard("Audio", nullptr);
            renderAudioRow();
            saveText("Audio codec", nullptr, "render_audio_codec", "aac", "aac");
            saveVolume("Music volume", "render_music_volume");
            saveVolume("Sound effects volume", "render_sfx_volume",
                       "GD's own game sounds: the death sound, the level complete sound and the like.\n"
                       "Not the level's own sounds (that's Trigger sound volume) and not click sounds.");
            saveVolume("Trigger sound volume", "render_trigger_sfx_volume",
                       "The sounds the level's creator placed with SFX triggers.\n"
                       "Not GD's own game sounds (that's Sound effects volume).");
            saveSwitch("Separate audio tracks", "Four tracks: everything mixed, then the music, the sound effects and "
                                                "the frame-window sounds on their own",
                       "render_split_audio_tracks", false);
            saveSwitch("Play audio while rendering", nullptr, "render_preview_audio", false);
            kit::EndCard();

            kit::BeginCard("Timing", nullptr);
            saveSeconds("Fade in", "render_fade_in", 1.5, 5.f);
            saveSeconds("Fade out", "render_fade_out", 1.5, 5.f);
            saveWhole("Seconds after the end", "Keeps recording once the level is over", "render_seconds_after", 3, 0, 60);
            saveSwitch("Leave the level when done", nullptr, "render_auto_exit", false);
            kit::EndCard();

            kit::BeginCard("Output", nullptr);
            saveText("Folder", "Blank uses the default folder", "render_output_folder", "", "default");
            renderNameRow(true);
            kit::EndCard();

            kit::BeginCard("Intro card", "anticroom's title card at the start of the video, inspired by NaN GD");
            ImGui::PushID("intro");
            RenderIntroSettings const d;
            bool intro = mod->getSavedValue<bool>("render_intro_enabled", d.m_enabled);
            bool introChanged = false;
            if (kit::FeatureBegin("Show the intro card", nullptr, &intro, nullptr, &introChanged)) {
                saveSwitch("Use the level's name", nullptr, "render_intro_auto_name", d.m_autoLevelName);
                if (!mod->getSavedValue<bool>("render_intro_auto_name", d.m_autoLevelName))
                    saveText("Name", nullptr, "render_intro_name", d.m_levelName.c_str(), "");
                // The rest of the card's lines (RenderIntroSettings::load reads
                // them; they had no fields until 2026-10-27). Blank hides a line.
                saveText("Subtitle", "Under the name. Blank hides any line", "render_intro_note",
                         d.m_levelNote.c_str(), "");
                saveText("Heading 1", nullptr, "render_intro_heading_1", d.m_heading1.c_str(), "");
                saveText("Heading 2", nullptr, "render_intro_heading_2", d.m_heading2.c_str(), "");
                saveText("Heading 3", "{subfps} is the sub-tick rate", "render_intro_heading_3", d.m_heading3.c_str(),
                         "");
                saveText("Gray line", nullptr, "render_intro_grey", d.m_greyLine.c_str(), "");
                saveText("Bottom line", nullptr, "render_intro_footer", d.m_footerLine.c_str(), "");
                saveText("Legend title", "{tps} is the TPS", "render_intro_band_header", d.m_bandHeader.c_str(), "");
                saveText("Legend rows", "{range} is the frames, {hz} the click rate", "render_intro_band_line",
                         d.m_bandLine.c_str(), "");
                saveText("Legend times", "{ms} is the window in milliseconds", "render_intro_band_time",
                         d.m_bandTime.c_str(), "");
                saveText("Font", "GD's bigFont.fnt, or a .ttf file name", "render_intro_font", d.m_font.c_str(),
                         "bigFont.fnt");
                saveSeconds("Fade in", "render_intro_fade_in", d.m_fadeInTime, 5.f);
                saveSeconds("Hold", "render_intro_hold", d.m_holdTime, 10.f);
                saveSeconds("Fade out", "render_intro_fade_out", d.m_fadeOutTime, 5.f);
                kit::FeatureEnd();
            }
            if (introChanged)
                mod->setSavedValue<bool>("render_intro_enabled", intro);
            ImGui::PopID();
            kit::EndCard();
        }

        // Assistant Access (src/mcp). Since the -bz menu rewrite nothing called
        // Server::start or registerTools, so it could not be turned on at all.
        // The choice is remembered so it comes back after a restart (the
        // restart_game tool relies on that).
        // 8790, or GUCCIBOT_MCP_PORT when it is set (tools/assist.py gives each
        // of several test games its own port).
        int assistantPort() {
            static int const s_port = [] {
                char const* v = std::getenv("GUCCIBOT_MCP_PORT");
                int const p = v ? std::atoi(v) : 0;
                return p > 0 && p < 65536 ? p : 8790;
            }();
            return s_port;
        }
        bool g_assistantAccessFailed = false;
        // Running when GucciBot was switched off, so it comes back with it
        // (suspendAssistantAccess below; core/bot_switch.hpp).
        bool g_assistantSuspended = false;

        void setAssistantAccess(bool on) {
            auto* server = mcp::Server::get();
            g_assistantAccessFailed = false;
            g_assistantSuspended = false;
            if (on) {
                if (server->tools().empty())
                    mcp::registerTools(*server);
                if (!server->running() && !server->start(assistantPort()))
                    g_assistantAccessFailed = true;
            } else {
                server->stop();
            }
            Mod::get()->setSavedValue<bool>("assistant_access", on && server->running());
        }

        // BIG BRRRR's menu effects (drawMain). The window moves by the change
        // from last frame's offset, so it can still be dragged and settles
        // where it was once the drop stops.
        ImVec2 g_brrrOffset{0.f, 0.f};
        bool g_brrrWasOn = false;
        double g_brrrStart = 0.0; // ImGui time the song started
        unsigned g_brrrStarts = 0; // BigBrrrManager::starts() then

        // The gap the menu keeps from the game window's edges (drawMain, and
        // the Windows layout's bar, which every platform compiles).
        constexpr float kMenuMargin = menufit::kMargin;
#if !defined(GEODE_IS_MOBILE)
        // The window size the menu (drawMain) last made sure it fits.
        ImVec2 g_menuFitFor{0.f, 0.f};
        // GucciBot (2026-12-22): its size and place past 1.40x Text size, and
        // the ones it goes back to at 1.40x and under (ui/menu_fit.hpp).
        menufit::Fit g_menuFit;
        // Settings > Look's Center the menu (Nigel, 2026-11-23): the menu goes
        // back to the middle of the game's window at its next draw, once. On
        // its own it's centered only the first time it opens in a launch, and
        // a drag is kept after that.
        bool g_centerMenu = false;
        // A test's move (gucci_menu's move: a hidden test game has no mouse to
        // drag it with): its top-left corner goes here at the next draw, once.
        std::optional<ImVec2> g_menuMoveTo;
#endif

        // Settings > Look's Text size, 0.80x to 2.00x. Past 1.40x the menu's
        // fixed sizes grow with it (Look::roomScale) and the fonts are baked
        // bigger, once the slider is let go (Look::beforeFrame).
        // The tour (drawTour) turns the pages of the usual menu, so it isn't
        // there in the small menu and the Windows layout.
        bool g_tourAsked = false;
        ImVec2 g_menuFoot;  // the middle of the menu's lower edge
        bool tourFits() {
            return !g_compact && !layout::windows();
        }

        void textSizeRow() {
            kit::RowBegin("Text size", nullptr);
            bool const changed =
                kit::SliderFloat("##slider", &look().textScale, 0.8f, Look::kMaxTextScale, "%.2fx");
            bool const taken = ImGui::IsItemActivated();
            bool const held = ImGui::IsItemActive();
            float const at = ImGui::GetItemRectMin().y;
            float const tall = ImGui::GetItemRectSize().y;
            // Until then the text is ahead of the sizes round it.
            if (held && look().textScale > Look::kRoomyTextScale)
                kit::Hint("The menu grows to fit once you let go.");
            kit::RowEnd();
            if (changed)
                saveSettings();
            // The search's hidden copy of the page isn't the one held.
            if (search::indexing())
                return;
            // GucciBot (2026-12-22): the text above the slider grows while
            // it's dragged, so it slid down the page and out of sight. The
            // page scrolls with it instead: the slider stays at the height it
            // was taken at, and there again once the menu has grown (or at the
            // nearest in view: in the Windows layout the bar above grows too).
            static float s_takenAt = 0.f;
            static int s_keepFor = 0;  // frames
            if (taken)
                s_takenAt = at;
            if (held)
                s_keepFor = 12;
            else if (s_keepFor > 0)
                --s_keepFor;
            if (s_keepFor <= 0)
                return;
            for (ImGuiWindow* w = ImGui::GetCurrentWindow(); w;
                 w = (w->Flags & ImGuiWindowFlags_ChildWindow) != 0 ? w->ParentWindow : nullptr)
                if ((w->Flags & ImGuiWindowFlags_NoScrollWithMouse) == 0) {  // not the card, which grows to fit
                    float want = s_takenAt;
                    if (!held) {
                        float const top = w->InnerRect.Min.y + 8.f;
                        want = std::clamp(want, top, std::max(top, w->InnerRect.Max.y - tall - 8.f));
                    }
                    if (std::fabs(at - want) >= 1.f)
                        ImGui::SetScrollY(w, w->Scroll.y + at - want);
                    break;
                }
        }

        // The opening video's one switch, in Settings and as the first thing the
        // menu ever shows after it has played.
        void openingVideoSwitch() {
            bool on = openingvideo::on();
            if (kit::SwitchRow("Play it when the game opens", "On, it plays every time. Off, it doesn't", &on))
                openingvideo::setOn(on);
        }

        void pageSettings() {
            // The master switch (core/bot_switch.hpp), asked for by dihmaster500.
            kit::BeginCard(brandName(), "Done botting? Switch it off: it leaves the game until you switch it back on, "
                                        "no restart needed.");
            bool botOn = botswitch::wanted();
            if (kit::SwitchRow(brandName(), branded("Off, the game runs as if GucciBot weren't installed").c_str(),
                               &botOn))
                botswitch::request(botOn);
            if (auto const* why = botswitch::waitingFor())
                kit::Hint(branded(why).c_str());
            // The update checker (core/update_check.cpp): once a launch, from
            // GitHub's releases, when the main menu first shows.
            {
                auto* mod = Mod::get();
                bool check = mod->getSavedValue<bool>("update_check", true);
                if (kit::SwitchRow("Check for updates",
                                   branded("Once a launch, says when a newer GucciBot is out").c_str(), &check))
                    mod->setSavedValue("update_check", check);
                if (check) {
                    bool pre = mod->getSavedValue<bool>("update_prereleases", false);
                    if (kit::SwitchRow("Pre-releases too", "Betas count (they always do while you run one)", &pre))
                        mod->setSavedValue("update_prereleases", pre);
                }
            }
            // GucciBot (2026-11-24, 2.0.1): which GD and Geode this file is
            // for, for the move from GD 2.2081 to 2.2091 (core/gd_version.hpp).
            kit::Hint(branded(gucci::buildLabel()).c_str());
            kit::EndCard();

            // The opening video (ui/opening_video.hpp). Not on phones, which have
            // nothing to decode it with.
            if constexpr (openingvideo::available()) {
                kit::BeginCard("Opening video", "The video that plays when the game opens. Press Esc to skip it.");
                openingVideoSwitch();
                char const* whyNot = openingvideo::whyNot();
                if (whyNot)
                    ImGui::BeginDisabled();
                if (kit::Button("Watch it again", Tone::Plain)) {
                    setOpen(false);
                    openingvideo::watchAgain();
                }
                if (whyNot) {
                    ImGui::EndDisabled();
                    kit::Hint(whyNot);
                }
                kit::EndCard();
            }

            // Auto safe mode and the cheat dot (hacks/safemode.hpp), dihmaster500's ask.
            kit::BeginCard("Safe mode", "While a cheat is on, a run doesn't count: no completion, no new best, "
                                        "nothing sent to the servers.");
            if (safemode::forced())
                kit::Note("A test run turned safe mode on for this launch: no run counts, cheat or not, until the "
                          "game is next started normally.",
                          Tone::Warn);
            bool safe = safemode::autoSafeMode();
            if (kit::SwitchRow("Auto safe mode", "Off, a red dot shows in the top-left corner while a cheat is on",
                               &safe))
                safemode::setAutoSafeMode(safe);
            bool green = safemode::greenDot();
            if (kit::SwitchRow("Green dot when clean", "A green dot in the top-left corner while no cheat is on",
                               &green))
                safemode::setGreenDot(green);
            if (safemode::unlocked()) {
                bool hide = safemode::dotHidden();
                if (kit::SwitchRow("Hide the red dot", "Owner only", &hide))
                    safemode::setDotHidden(hide);
                if (kit::Button("Lock", Tone::Plain))
                    safemode::lock();
            } else {
                static std::string s_password;
                static bool s_wrong = false;
                kit::RowBegin("Owner password", "Lets the owner hide the red dot");
                kit::InputText("owner-password", &s_password, "password", ImGuiInputTextFlags_Password);
                if (kit::Button("Unlock", Tone::Plain)) {
                    s_wrong = !safemode::unlock(s_password);
                    s_password.clear();
                }
                kit::RowEnd();
                if (s_wrong)
                    kit::Hint("That isn't it.");
            }
            kit::EndCard();

            // Saved as they change, as everything else here is: they were only
            // saved when the menu closed, so a crash before that lost them.
            kit::BeginCard("Look", nullptr);
            // The theme is picked on the Themes page, or here while disguised:
            // GBot takes the Themes page out of the sidebar. A plain dropdown
            // here (Nigel, 2026-11-22: the whole Themes page drawn here was too
            // much for GBot's plain look); picking works as a tile's click
            // does (pages/themes.cpp). Custom themes are made and edited on the
            // Themes page, back in the sidebar with any other theme.
            if (disguised()) {
                auto const& builtinList = themes::builtins();
                auto const& customList = themes::customs();
                std::vector<const char*> names;
                names.reserve(builtinList.size() + customList.size());
                int current = 0;
                for (auto const& t : builtinList) {
                    if (themes::activeId() == t.id)
                        current = static_cast<int>(names.size());
                    names.push_back(t.name.c_str());
                }
                for (auto const& t : customList) {
                    if (themes::activeId() == kCustomThemeId && themes::activeCustomName() == t.name)
                        current = static_cast<int>(names.size());
                    names.push_back(t.name.c_str());
                }
                int pick = current;
                if (kit::DropdownRow("Theme", nullptr, &pick, names.data(), static_cast<int>(names.size())) &&
                    pick != current) {
                    endTestTheme();
                    if (pick < static_cast<int>(builtinList.size()))
                        themes::setActive(builtinList[static_cast<size_t>(pick)].id);
                    else
                        themes::setActiveCustom(customList[static_cast<size_t>(pick) - builtinList.size()].name);
                    saveSettings();
                }
            }
            textSizeRow();
            {
                // In percent; saved as 0.4 to 1.
                float percent = std::round(look().menuOpacity * 100.f);
                if (kit::SliderRow("Menu opacity", "How solid the menu is. The boxes over the level stay as they are",
                                   &percent, Look::kMinMenuOpacity * 100.f, 100.f, "%.0f%%")) {
                    look().menuOpacity = std::clamp(percent / 100.f, Look::kMinMenuOpacity, 1.f);
                    saveSettings();
                }
            }
#if defined(GEODE_IS_MOBILE)
            {
                // Applied when the finger lifts: the slider grows and shrinks
                // with the menu, so following it live would chase the finger.
                static float s_menuScale = look().menuScale;
                kit::RowBegin("Menu size", "Bigger or smaller than the size picked for this screen");
                kit::SliderFloat("menuscale", &s_menuScale, 0.6f, 1.6f, "%.2fx");
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    look().menuScale = s_menuScale;
                    saveSettings();
                }
                if (!ImGui::IsItemActive())
                    s_menuScale = look().menuScale;
                kit::RowEnd();
            }
#endif
            if (tourFits()) {
                kit::RowBegin("Quick tour", "What the menu's pages are for");
                if (kit::Button("Show me"))
                    g_tourAsked = true;
                kit::RowEnd();
            }
            if (kit::SwitchRow("Cycle the accent color", nullptr, &look().accentCycle))
                saveSettings();
            // While disguised (GBot) it names no themes: the others' names are
            // the mod's own.
            if (kit::SwitchRow("Animations",
                               disguised() ? "Switches slide and the menu's backdrops move"
                                           : "Switches slide, accents pulse, the JMF sky and JupiterBot's turn, "
                                             "SolarBot's Janet glows, BrrrBot's snow falls",
                               &look().effects))
                saveSettings();
            // Explicit content (Nigel, 2026-11-22), off by default: the themes'
            // songs and their few explicit lines (ui.hpp). Not shown while
            // disguised: GBot has no songs and names no themes.
            if (!disguised()) {
                bool explicitOn = explicitContent();
                if (kit::SwitchRow("Explicit content",
                                   "Turns on the themes' songs, which have explicit lyrics, and their suggestive "
                                   "jokes and quotes. Words and music only, nothing graphic",
                                   &explicitOn))
                    setExplicitContent(explicitOn);
            }
            bool compact = g_compact;
            if (kit::SwitchRow("Compact mode", "A small quick-controls window instead of this one", &compact))
                setCompactMode(compact);
            // Pages (this window) or Windows (each card its own window, with
            // a bar for the pages and the search box). Both draw the same
            // cards, so every switch here works the same in either.
            if (layout::available()) {
                int lay = layout::windows() ? 1 : 0;
                const char* const kLayouts[] = {"Pages", "Windows"};
                if (kit::ChoiceRow("Layout", "Windows: every card in its own window you can drag and collapse", &lay,
                                   kLayouts, 2))
                    layout::setWindows(lay == 1);
                if (layout::windows()) {
                    kit::RowBegin("Window places", "Puts every window back in its column, none collapsed");
                    if (kit::Button("Tile them again", Tone::Plain))
                        layout::resetPlaces();
                    kit::RowEnd();
                }
#if !defined(GEODE_IS_MOBILE)
                else {
                    // Pages: this window, back in the middle of the game's
                    // window (drawMain). A phone's fills the screen, and has
                    // no Layout choice to get here.
                    kit::RowBegin("Menu position", "Puts this window back in the middle of the game's window");
                    if (kit::Button("Center the menu", Tone::Plain))
                        g_centerMenu = true;
                    kit::RowEnd();
                }
#endif
            } else {
                kit::RowBegin("Layout", "Phones keep Pages: the windows need a mouse");
                kit::Label("Pages", Tone::Muted);
                kit::RowEnd();
            }
            kit::EndCard();

#if defined(GEODE_IS_IOS)
            // The bindings have no keyboard dispatcher to hook on iOS
            // (hacks/keybinds.cpp), so a key set here would never fire.
            kit::BeginCard("Keybinds", nullptr);
            kit::Note(branded("Keys don't reach GucciBot on iOS: open the menu from the pause menu's GucciBot button.")
                          .c_str(),
                      Tone::Muted);
#else
            kit::BeginCard("Keybinds", "Click a key, then press the new one, or hold two or three together (H + B). To "
                                       "unbind it, right-click it, or click it and press Esc.");
            for (auto const& slot : kKeySlots)
                if (kit::KeyRow(slot.label, slot.hint, &(g_keys.*(slot.field)))) {
                    keepMenuKey();
                    saveSettings();
                }
#if !defined(GEODE_IS_MOBILE)
            // Switches given one of their own (ui/switch_keys.hpp).
            kit::Hint("Any other switch in the menu can have one too: right-click the switch.");
            for (auto& b : switchkeys::all()) {
                if (b.key == 0 && detail::captureTarget() != &b.key)
                    continue;
                ImGui::PushID(&b);  // two switches can have the same name
                if (kit::KeyRow(b.row.c_str(), fmt::format("{}, {}", b.page, b.card).c_str(), &b.key))
                    saveSettings();
                ImGui::PopID();
            }
#endif
#endif
            kit::EndCard();

            pages::discordCard();

            kit::BeginCard("Assistant Access",
                           "Lets an AI assistant on this computer read the game and drive it: step, press, record, "
                           "open levels, restart. 127.0.0.1 only, but no password, so leave it off when you're not "
                           "using it.");
            auto* server = mcp::Server::get();
            bool access = server->running();
            if (kit::SwitchRow("Assistant Access", "Off by default; remembered once you turn it on", &access))
                setAssistantAccess(access);
            if (server->running())
                kit::Hint(fmt::format("Listening on 127.0.0.1:{}", server->port()).c_str());
            else if (g_assistantAccessFailed)
                kit::Note(fmt::format("It could not start: something else is using port {}. guccibot_mcp.log has the "
                                      "details.",
                                      assistantPort())
                              .c_str(),
                          Tone::Warn);
            kit::EndCard();

            // The startup self-check (tools/selfcheck.hpp): its results were
            // only in Geode's log.
            kit::BeginCard("Diagnostics", "What GucciBot checked about itself when the game started.");
            if (!gbcheck::g_ranOnce) {
                kit::Hint("The startup self-check hasn't run in this launch.");
            } else {
                if (gbcheck::g_failCount == 0)
                    kit::Chip(fmt::format("All {} checks passed", gbcheck::g_passCount).c_str(), Tone::Good);
                else
                    kit::Chip(fmt::format("{} of {} checks failed",
                                          gbcheck::g_failCount,
                                          gbcheck::g_passCount + gbcheck::g_failCount)
                                  .c_str(),
                              Tone::Bad);
                if (gbcheck::g_engineSkippedWhy)
                    kit::Note(fmt::format("The engine's checks (midhooks and patches) expected none: {}.",
                                          gbcheck::g_engineSkippedWhy)
                                  .c_str(),
                              Tone::Warn);
                for (auto const& r : gbcheck::g_results)
                    if (!r.passed)
                        kit::Note(fmt::format("{}: {}", r.name, r.detail.empty() ? "failed" : r.detail).c_str(),
                                  Tone::Bad);
                if (ImGui::TreeNode("Every check")) {
                    for (auto const& r : gbcheck::g_results)
                        kit::Hint(fmt::format("{} {}{}{}",
                                              r.passed ? "OK  " : "FAIL",
                                              r.name,
                                              r.detail.empty() ? "" : ": ",
                                              r.detail)
                                      .c_str());
                    ImGui::TreePop();
                }
            }
#if GB_SAFETY_2209
            pages::safetyBlock();
#endif
            // The tick logs (GucciUpdater::m_logFrameIncrements): saved since
            // before 2.0, with no row until now. For chasing a desync.
            kit::Gap(0.3f);
            // (The disguise doesn't name the files: they say guccibot.)
            if (kit::SwitchRow("Log frame increments",
                               disguised()
                                   ? "Writes every frame-counter change and every input played back to log files "
                                     "in the mod's save folder. For chasing a desync"
                                   : "Writes every frame-counter change to guccibot_frameinc.log and every input "
                                     "played back to guccibot_slope.log, in the mod's save folder. For chasing a "
                                     "desync",
                               &GucciEngine::get()->updater.m_logFrameIncrements))
                saveEngineSwitch("debug_tick_logs", GucciEngine::get()->updater.m_logFrameIncrements);
            kit::EndCard();
            // GBot (the disguise) has no BIG BRRRR and doesn't mention it: the
            // card, the last one here, isn't drawn. Its saved switches are
            // untouched, so it's back with any other theme.
            if (disguised())
                return;

            kit::BeginCard("BIG BRRRR", "You'll know it when you see it.");
            if (themes::active().noBrrr) {
                // No controls: it can't play here (brrrFollowsTheme).
                kit::Note(fmt::format("{} has no BIG BRRRR.", themes::active().name).c_str(), Tone::Muted);
            } else {
                auto* brrr = BigBrrrManager::get();
                bool brrrOn = brrr->enabled;
                // With Explicit content off no theme's own song plays (bigbrrr.cpp
                // start), so the switch says why nothing does.
                if (kit::SwitchRow("BIG BRRRR",
                                   explicitContent() ? nullptr
                                                     : "The themes' songs play with Explicit content on (Look, above). A "
                                                       "track in the BIG BRRRR folder plays either way",
                                   &brrrOn))
                    brrr->setEnabled(brrrOn);
                // Start at the drop (Nigel, 2026-11-23), on by default and saved
                // like Shake and Flicker: a theme's bundled song starts at its
                // drop, your own song at its start time (the row below). A drop
                // that's playing starts over, from there or from the start.
                {
                    using Source = BigBrrrManager::Source;
                    // What would play (BigBrrrManager::pick lists the BIG BRRRR
                    // folder), looked up twice a second, not every frame.
                    static BigBrrrManager::Song s_song;
                    static double s_songAt = -1.0;
                    static std::string s_startError;
                    double const now = ImGui::GetTime();
                    if (s_songAt < 0.0 || now < s_songAt || now - s_songAt >= 0.5) {
                        s_song = brrr->pick();
                        s_songAt = now;
                    }
                    bool const own = BigBrrrManager::ownSong(s_song.source);
                    double const drop = activeThemeAudio().dropOffsetSec;
                    std::string const dropHint =
                        own ? std::string("On, your song starts at its start time. Off, from the start")
                        : s_song.source != Source::Theme
                            ? std::string("On, a theme's song starts at its drop, and your own song at its start "
                                          "time. Off, every song plays from the start")
                        : drop > 0.0 ? fmt::format("On, this theme's song starts {:.1f} s in, at its drop. Off, from "
                                                   "the start",
                                                   drop)
                                     : std::string("This theme's drop is at the start of its song, so it plays from "
                                                   "the start either way");
                    if (kit::SwitchRow("Start at the drop", dropHint.c_str(), &brrr->startAtDrop)) {
                        saveEngineSwitch("brrr_start_at_drop", brrr->startAtDrop);
                        if (brrr->enabled)
                            brrr->setEnabled(true);
                    }
                    // Your own song's start time (Nigel, 2026-11-23: it starts
                    // from its beginning, "but you should be able to set an
                    // offset"), for the song that would play, in playback's
                    // order: the folder's file (saved for its name), else a
                    // custom theme's own track (its "Drop starts at"). Read
                    // fresh each frame; typed values count once the box lets go.
                    if (own) {
                        bool const folder = s_song.source == Source::Folder;
                        std::string const file = gucci::pathToString(s_song.path.filename());
                        float start = static_cast<float>(folder ? BigBrrrManager::songStart(file) : drop);
                        std::string const startHint =
                            !brrr->startAtDrop ? std::string("Used with Start at the drop on")
                            : folder           ? fmt::format("Where your song starts (saved for {})", file)
                                               : std::string("Where your song starts (saved in this theme)");
                        ImGui::BeginDisabled(!brrr->startAtDrop);
                        kit::RowBegin("Start time (seconds)", startHint.c_str());
                        if (kit::InputFloatCommit("brrr_start", &start, 1.f, "%.1f"))
                            s_startError = setBrrrSongStart(start);
                        kit::RowEnd();
                        ImGui::EndDisabled();
                        if (!s_startError.empty())
                            kit::Note(s_startError.c_str(), Tone::Bad);
                    } else {
                        s_startError.clear();
                    }
                }
                // GucciBot (2026-10-23): Shake and Flicker are saved (they reset at
                // every launch); the switch itself stays per launch, as it starts
                // the music.
                if (kit::SwitchRow("Shake", "The menu shakes with the bass", &brrr->shakeEnabled))
                    saveEngineSwitch("brrr_shake", brrr->shakeEnabled);
                if (kit::SliderRow("Flicker", "How hard the menu flickers with the bass", &brrr->flickerIntensity,
                                   0.f, 1.f, "%.2f"))
                    saveFloat("brrr_flicker", brrr->flickerIntensity);
                if (kit::Button("Open the BIG BRRRR folder"))
                    brrr->openBrrrFolder();
                kit::Hint("A track you put in this folder plays instead of every theme's own, until you take it out.");
            }
            kit::EndCard();
        }

        // Juice's name plays his song (audio/juice_song.hpp; Nigel, 2026-11-23):
        // a button the size of the name just drawn at `at`, over it, so the page
        // looks as it did. The hand cursor and a short tooltip say it can be
        // clicked. A tap does it on a phone.
        void songName(ImVec2 at, ImVec2 size) {
            if (size.x <= 0.f || size.y <= 0.f)
                return;
            ImGui::SetCursorScreenPos(at);
            bool const clicked = ImGui::InvisibleButton("##juice_song", size);
            // For Assistant Access's gucci_ui and gucci_ui_press: a button named Juice.
            if (probe::on())
                probe::button("Juice", Tone::Plain);
            if (ImGui::IsItemHovered()) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
#if defined(GEODE_IS_MOBILE)
                kit::Tooltip("%s", juicesong::playing() ? "Tap to stop Juice's song" : "Juice made a song: tap to play");
#else
                kit::Tooltip("%s", juicesong::playing() ? "Click to stop Juice's song" : "Juice made a song: click to play");
#endif
            }
            if (clicked)
                juicesong::toggle();
        }

        void pageCredits() {
            // Juice's song plays only while this page is up (not the search's
            // hidden pass over every page).
            if (!search::indexing())
                juicesong::shown();
            kit::BeginCard("Credits", nullptr);
            if (auto const& badge = themes::active().badge; !badge.empty())
                kit::Chip(badge.c_str(), Tone::Accent);
            // In groups, ranked by how much each helped GucciBot (Nigel,
            // 2026-11-29): Nigelx1, then Code, the beta team, promo help and the
            // source code used, with Gucci Mane under a line of his own at the
            // end. The same people, lines and order as about.md, README and the
            // site.
            struct Line {
                const char* group;  // the heading above this name, the first of its group (else nullptr)
                const char* who;
                const char* what;
                bool song = false;  // the name plays Juice's song (songName)
            };
            const Line lines[] = {
                {nullptr, "Nigelx1", "Creator and owner of GucciBot; every idea, every theme, every decision is his call."},
                {"Code", "Claude", "Wrote the code. Essentially the whole codebase, not a euphemism."},
                {nullptr, "anticroom", "Calculate is anticroom's analyzer, ported in near-verbatim; sub-tick CBF recording and the render intro card too."},
                {"Betatesting Team", "Juice", "Designed the frame-window algorithm GucciBot ran on through 1.7 and the marker shapes in 1.8, and his Alignment-Independent method is back as Calculate's suggestion; lead co-tester.", true},
                {nullptr, "DenisGMD", "Tests on Windows and Android, on both GD versions, and sent in many bug reports "
                                      "and suggestions."},
                {nullptr, "dihmaster500", "Tester; asked for auto safe mode and the Disable bot switch, and his testing "
                                          "caught safe mode breaking start positions."},
                {nullptr, "GWDdoS", "Optimization help, and the cleanup that got the repo public-ready; also built Astral."},
                {nullptr, "khoa", "Tests on iPhone; sent the crash log behind 2.0.1's Edit-exit crash fix, and screenshots "
                                  "of a Layout mode bug."},
                {nullptr, "Joel", "Tests on Android, and reported Calculate not running there, which led to a fix in "
                                  "2.0.1."},
                {nullptr, "Jack", "An admin of Nigel's Discord server."},
                {nullptr, "Rylan", "An admin of Nigel's Discord server."},
                {"Promo Help", "DashBlaze", "Promo help."},
                {nullptr, "Isaiah", "Promo help."},
                {"Source code and ideas used", "Absent", "Absense; the Pathfinder's default engine is Absent's."},
                {nullptr, "Bogdaner09", "Made click indicators free and open source after a paid one turned out to be an "
                                        "exit scam; ours are built around his."},
                {nullptr, "ToastexGD", "Built ToastyReplay, the project GucciBot started as."},
                {nullptr, "C0nscious", "Implemented NaN GD's L* formula as Frame Window Counter (MIT)."},
            };
            auto const credit = [](Line const& l) {
                {
                    UseFont f(Font::Strong);
                    ImVec2 const at = ImGui::GetCursorScreenPos();
                    ImGui::TextUnformatted(l.who);
                    if (l.song && !search::indexing())
                        songName(at, ImGui::CalcTextSize(l.who));
                }
                kit::Hint(l.what);
                kit::Gap(0.25f);
            };
            for (auto const& l : lines) {
                if (l.group)
                    kit::Section(l.group);
                credit(l);
            }
            // Gucci Mane isn't one of the last group's: a line sets him apart.
            kit::Divider();
            credit({nullptr, "Gucci Mane", "He's the truth. Brrr."});
            kit::Hint("GucciBot is free software under the GNU General Public License v3.0.");
            kit::EndCard();
        }

        struct Page {
            const char* title;
            void (*draw)();
            void (*backdrop)() = nullptr;  // drawn first, under the whole window (sidebar included)
            bool (*hidden)() = nullptr;    // out of the sidebar while this says so
        };

        // The JMF Trainer's colours over the whole menu while it is the page.
        struct PageLook {
            bool on;
            explicit PageLook(bool jmf) : on(jmf) {
                if (on)
                    pages::jupiterLookPush();
            }
            ~PageLook() {
                if (on)
                    pages::jupiterLookPop();
            }
        };
        const Page kPages[] = {
            {"Macro", pageMacro},
            {"Hacks", pageHacks},
            {"Macro Tools", pageMacroTools},
            {"Calculate", pages::calculate},
            // GucciBot's alone, and it says "Jupiter My Favourite": while
            // disguised (GBot) it would give the mod away.
            {"JMF Trainer", pages::jupiterTrainer, pages::jupiterBackdrop, disguised},
            {"Trainer", pages::anyTrainer},
            {"Pathfinder", pagePathfinder},
            {"Render", pageRender},
            {"Click sounds", pages::clickSounds},
            // While disguised (GBot) its picker is on Settings instead.
            {"Themes", pages::themes, nullptr, disguised},
            {"Settings", pageSettings},
            // It names GucciBot and everyone behind it, so while disguised
            // (GBot) it's out of the sidebar too (Nigel, 2026-11-01: "yeah
            // hide it"). Geode's own page for the mod still has the credits.
            {"Credits", pageCredits, nullptr, disguised},
        };
        constexpr int kPageCount = static_cast<int>(sizeof(kPages) / sizeof(kPages[0]));

        // The page can't be one the sidebar hides (Themes, the JMF Trainer
        // and Credits, while disguised): picking GBot on Themes leaves it
        // there, so it goes to Settings, where the picker is then, and so
        // does a test's GBot put on over the JMF page or Credits. Found by
        // its draw function, not its place.
        void leaveHiddenPage() {
            if (!kPages[g_page].hidden || !kPages[g_page].hidden())
                return;
            for (int i = 0; i < kPageCount; ++i)
                if (kPages[i].draw == pageSettings) {
                    g_page = i;
                    return;
                }
            g_page = 0;
        }

        // ------------------------------------------------------------ windows

        // What the bot is doing, for the status bar's chip.
        struct Doing {
            const char* what;
            Tone tone;
        };
        Doing doing() {
            auto* gb = GucciEngine::get();
            if (SLRenderer::get()->isRecording() || SLRenderer::get()->finishing())
                return {"RENDERING", Tone::Bad};
            if (::Bot::get()->frameWindow().running() || gb->analyzerOwnsRun())
                return {"CALCULATING", Tone::Accent};
            if (absense::isRunning() || Pathfinder::get()->active || aiRunning())
                return {"PATHFINDING", Tone::Accent};
            if (gb->isRecording())
                return {"RECORDING", Tone::Bad};
            if (gb->isPlaying())
                return {"PLAYING", Tone::Good};
            return {"IDLE", Tone::Muted};
        }

        // ...and the numbers beside it.
        std::string statusNumbers() {
            auto* gb = GucciEngine::get();
            auto const& upd = gb->updater;
            std::string const frame = PlayLayer::get() ? fmt::format("frame {}  |  ", upd.getFrame()) : "";
            return fmt::format("{}{:.0f} TPS  |  {:.2f}x  |  {} inputs", frame, upd.m_tps, upd.m_speedhack,
                               gb->replay.m_actionAtom.m_actions.size());
        }

        // What the bot is doing, in colour, with the numbers that go with it:
        // the old menu's status bar, under every page's title. Said in words
        // by ui::statusLine, from the same two.
        void statusBar() {
            auto const now = doing();
            kit::Chip(now.what, now.tone);
            // Safe mode forced on by a test run (hacks/safemode.hpp), where its
            // screenshots show it.
            if (safemode::forced()) {
                ImGui::SameLine();
                kit::Chip("SAFE", Tone::Good);
            }
            ImGui::SameLine();
            UseFont f(Font::Small);
            ImGui::PushStyleColor(ImGuiCol_Text, look().pal.muted);
            std::string const numbers = statusNumbers();
            kit::NextLineIfFull(ImGui::CalcTextSize(numbers.c_str()).x);
            ImGui::TextUnformatted(numbers.c_str());
            ImGui::PopStyleColor();
        }

        // The theme's falling snow (BrrrBot's), drawn under the whole window
        // the way a page's backdrop is, so the cards stand in front of it.
        // Only while the Look's animations are on. Each flake's place comes
        // from the clock, so nothing is kept between frames, and a resized
        // window just spreads them out.
        void drawSnow() {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImVec2 const a = ImGui::GetWindowPos();
            ImVec2 const size = ImGui::GetWindowSize();
            dl->PushClipRect(a, ImVec2(a.x + size.x, a.y + size.y), true);
            double const t = ImGui::GetTime();
            constexpr int kFlakes = 60;
            for (int i = 0; i < kFlakes; ++i) {
                // Fixed for each flake, from its number: where it starts, its
                // sway, and how near it is (nearer is bigger, brighter, faster).
                auto const rnd = [i](uint32_t salt) {
                    uint32_t h = static_cast<uint32_t>(i + 1) * 2654435761u ^ salt * 0x9E3779B9u;
                    h ^= h >> 15;
                    h *= 0x2C1B3C6Du;
                    h ^= h >> 12;
                    return static_cast<float>(h & 0xFFFFu) / 65535.f;
                };
                float const close = rnd(1);  // 0 far .. 1 near
                float const r = 1.f + 1.8f * close;
                double const fall = 14.0 + 34.0 * close;  // units a second
                double const span = size.y + 2.f * r;
                float const y = static_cast<float>(std::fmod(rnd(2) * span + t * fall, span)) - r;
                float const sway = (4.f + 6.f * close) * static_cast<float>(std::sin(t * (0.5 + rnd(3)) + rnd(4) * 6.2831853));
                float const x = std::fmod(rnd(5) * size.x + sway + size.x, size.x);
                dl->AddCircleFilled(ImVec2(a.x + x, a.y + y), r, u32(ImVec4(1.f, 1.f, 1.f, 0.25f + 0.45f * close)), 8);
            }
            dl->PopClipRect();
        }

        // The theme's scene (themes.hpp): what it wears over the colours
        // refresh() worked out, on every window the shell draws, so after each
        // refresh(). Applied, never borrowed through pages::jupiterTrainer(),
        // which would count the JMF page as open and run its clock and music.
        void sceneLook() {
            switch (themes::active().scene) {
                case themes::Scene::Jupiter: pages::jupiterLookApply(); break;
                case themes::Scene::Solar: pages::solarLookApply(); break;
                default: break;
            }
        }

        // A theme with no BIG BRRRR (SolarBot's, JupiterBot's, GBot's) stops a
        // drop that's playing, however it was picked, and the next theme with
        // one starts it again: the switch stays the user's. Switching the bot
        // off stops BIG BRRRR for good (botswitch's stopEverything), so it
        // ends a hold too: the drop doesn't come back after.
        //
        // GucciBot (2026-11-09): a theme picked while the drop plays takes it
        // over, on its own track from its own drop. start() picks the file
        // once, when the drop starts, so the new theme's beat ran over the old
        // theme's song (Nigel, 2026-11-07: LemonadeBot's and YoungstaBot's
        // songs "don't work"; Juice reported the same in 1.4.0, and the menu
        // rebuilt on 2026-10-01 lost that fix). Themes that share a track (the
        // three ToosiiBots, the ones on GucciBot's own) don't start it over.
        bool g_brrrHeld = false;
        std::string g_brrrFile;  // the theme track the playing drop started on
        void brrrFollowsTheme() {
            if (!botswitch::wanted()) {
                g_brrrHeld = false;
                g_brrrFile.clear();
                return;
            }
            auto* brrr = BigBrrrManager::get();
            if (themes::active().noBrrr) {
                if (brrr->enabled) {
                    brrr->setEnabled(false);
                    g_brrrHeld = true;
                }
                g_brrrFile.clear();
                return;
            }
            if (!brrr->enabled && !g_brrrHeld) {
                g_brrrFile.clear();
                return;
            }
            std::string file = activeThemeAudio().file;
            if (std::exchange(g_brrrHeld, false) || (!g_brrrFile.empty() && file != g_brrrFile))
                brrr->setEnabled(true);  // this theme's track, from its drop (or its start: Start at the drop)
            g_brrrFile = brrr->enabled ? std::move(file) : std::string();
        }

        // The theme's name at the top of the sidebar, after GucciBot's mark:
        // the iced cone's silhouette, taller than the name's line.
        // The row is the mark's height with the name centred on it: centred
        // on the name's own line instead, the cherry would poke out above the
        // sidebar and be cut off. Not while disguised: GBot shows nothing of
        // GucciBot's. A name too long for the room left beside the mark is
        // drawn a little smaller (three quarters at least) rather than cut
        // off; of the built-ins only the two longer ToosiiBot names, by 3 and
        // 5%. The mark is 1.6 times the name's line tall.
        //
        // GucciBot (2026-11-09, Nigel: "make the cone the same color as the
        // text beside it"): the mark is drawn in the name's own color on every
        // theme, the theme's accent, with the window's alpha applied as ImGui
        // applies it to the text. It was the card outline's color first
        // (Nigel, 2026-11-01), then a shade of the accent 4:1 off the backdrop.
        void sidebarName(const Palette& pal) {
            UseFont f(Font::Title);
            const char* name = themes::active().name.c_str();
            float const lineH = ImGui::GetTextLineHeight();
            float const rowY = ImGui::GetCursorPosY();
            ImVec2 const at = ImGui::GetCursorScreenPos();
            float indent = 0.f, rowH = lineH;
            if (!disguised()) {
                float const markH = std::round(lineH * 1.6f);
                // GetColorU32 scales by the style's alpha, as the text is drawn.
                float const markW = brand::drawMark(ImGui::GetWindowDrawList(), ImVec2(std::round(at.x), std::round(at.y)),
                                                    markH, ImGui::GetColorU32(pal.accent));
                if (markW > 0.f) {
                    indent = std::round(markW + lineH * 0.32f);
                    rowH = markH;
                }
            }
            float const room = ImGui::GetContentRegionAvail().x - indent;
            float const wide = ImGui::CalcTextSize(name).x;
            float const shrink = indent > 0.f && wide > room ? std::max(0.75f, room / wide) : 1.f;
            ImGui::SetCursorScreenPos(ImVec2(at.x + indent, std::round(at.y + (rowH - lineH * shrink) * 0.5f)));
            if (shrink < 1.f)
                ImGui::SetWindowFontScale(shrink);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.accent);
            ImGui::TextUnformatted(name);
            ImGui::PopStyleColor();
            if (shrink < 1.f)
                ImGui::SetWindowFontScale(1.f);
            // What follows starts under the whole row, as under a line.
            ImGui::SetCursorPosY(rowY + rowH + ImGui::GetStyle().ItemSpacing.y);
        }

        // ... and its picture behind the menu's pages.
        using Backdrop = void (*)();
        Backdrop sceneBackdrop() {
            switch (themes::active().scene) {
                case themes::Scene::Jupiter: return pages::jupiterBackdrop;
                case themes::Scene::Solar: return pages::solarBackdrop;
                case themes::Scene::Garden: return pages::gardenBackdrop;
                default: return nullptr;
            }
        }

        // Settings > Look > Menu opacity, for as long as it lives: the
        // windows' and cards' fills (the palette's backdrop and surface, and
        // the style's window and title bar colours) times look().menuOpacity,
        // put back after. Around the full menu and Compact mode only, so the
        // boxes over the level, drawn outside it, keep their own. At 1 it
        // touches nothing: the theme's look exactly.
        class MenuSeeThrough {
        public:
            MenuSeeThrough() {
                m_scale = std::clamp(look().menuOpacity, Look::kMinMenuOpacity, 1.f);
                if (m_scale >= 1.f)
                    return;
                m_on = true;
                look().menuSeeThrough = m_scale;
                auto& pal = look().pal;
                m_pal = pal;
                pal.opacity *= m_scale;  // the JMF look's sky reads this one
                pal.backdrop.w *= m_scale;
                pal.surface.w *= m_scale;
                ImVec4* c = ImGui::GetStyle().Colors;
                for (size_t i = 0; i < std::size(kSlots); ++i) {
                    m_cols[i] = c[kSlots[i]];
                    c[kSlots[i]].w *= m_scale;
                }
            }
            ~MenuSeeThrough() {
                if (!m_on)
                    return;
                look().menuSeeThrough = 1.f;
                look().pal = m_pal;
                ImVec4* c = ImGui::GetStyle().Colors;
                for (size_t i = 0; i < std::size(kSlots); ++i)
                    c[kSlots[i]] = m_cols[i];
            }
            MenuSeeThrough(MenuSeeThrough const&) = delete;
            MenuSeeThrough& operator=(MenuSeeThrough const&) = delete;

            // A theme's scene (the JMF sky, SolarBot's, the garden) and the
            // snow are pictures drawn on the window, solid whatever its
            // colour says: the vertices they added since `from`, faded the
            // same way.
            static void fade(ImDrawList* dl, int from) {
                float const scale = std::clamp(look().menuOpacity, Look::kMinMenuOpacity, 1.f);
                if (scale >= 1.f || !dl)
                    return;
                for (int i = std::max(0, from); i < dl->VtxBuffer.Size; ++i) {
                    ImU32& col = dl->VtxBuffer[i].col;
                    auto const a = static_cast<float>((col >> IM_COL32_A_SHIFT) & 0xFF);
                    auto const faded = static_cast<ImU32>(std::lround(a * scale));
                    col = (col & ~IM_COL32_A_MASK) | (faded << IM_COL32_A_SHIFT);
                }
            }

        private:
            static constexpr ImGuiCol kSlots[] = {ImGuiCol_WindowBg, ImGuiCol_TitleBg, ImGuiCol_TitleBgActive,
                                                  ImGuiCol_TitleBgCollapsed, ImGuiCol_MenuBarBg};
            float m_scale = 1.f;
            bool m_on = false;
            Palette m_pal;
            ImVec4 m_cols[std::size(kSlots)];
        };

        // The search's index (ui/search.hpp): every page the sidebar lists,
        // drawn once into a window off screen that takes no input, with the
        // kit reporting each card, row and button to the recorder. Clipped
        // off screen, the widgets draw nothing, so it costs about a frame's
        // layout. Never in a frame the menu probe is capturing.
        void drawSearchIndex() {
            if (!search::wantIndex())
                return;
            ImGui::SetNextWindowPos(ImVec2(-30000.f, -30000.f), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(620.f, 480.f), ImGuiCond_Always);
            ImGui::SetNextWindowBgAlpha(0.f);
            ImGuiWindowFlags const flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                                           ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
                                           ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings |
                                           ImGuiWindowFlags_NoBackground;
            // Drawn whether or not Begin says it's in view: it never is.
            ImGui::Begin("##gucci_search_index", nullptr, flags);
            search::indexBegin();
            for (int i = 0; i < kPageCount; ++i) {
                if (kPages[i].hidden && kPages[i].hidden())
                    continue;
                ImGui::PushID(i);
                search::indexPage(kPages[i].title);
                kPages[i].draw();
                ImGui::PopID();
            }
            search::indexEnd();
            ImGui::End();
        }

        // A switch's own hotkey went down (ui/switch_keys.hpp): its page is
        // drawn once, off screen like the index above, and the switch takes a
        // click there. Menu open or not.
        void drawSwitchPress() {
            std::string const* const title = switchkeys::wantedPage();
            if (!title)
                return;
            for (int i = 0; i < kPageCount; ++i) {
                if (kPages[i].title != *title || (kPages[i].hidden && kPages[i].hidden()))
                    continue;
                ImGui::SetNextWindowPos(ImVec2(-30000.f, -30000.f), ImGuiCond_Always);
                ImGui::SetNextWindowSize(ImVec2(620.f, 480.f), ImGuiCond_Always);
                ImGui::Begin("##gucci_switch_press", nullptr,
                             ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                 ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground);
                ImGui::PushID(i);
                search::hiddenPage(kPages[i].title);
                kPages[i].draw();
                search::hiddenPage(nullptr);
                ImGui::PopID();
                ImGui::End();
                break;
            }
            switchkeys::done();
        }

        void drawMain() {
            // A search result picked last frame: its page.
            if (auto const picked = search::takePick())
                for (int i = 0; i < kPageCount; ++i)
                    if (kPages[i].title == *picked && !(kPages[i].hidden && kPages[i].hidden())) {
                        g_page = i;
                        break;
                    }
            PageLook const pageLook(kPages[g_page].draw == pages::jupiterTrainer);
            auto const& pal = look().pal;
            ImGuiIO const& io = ImGui::GetIO();
            // Past 1.40x Text size the window's first and least size and the
            // search box grow with the text (Look::roomScale; 1 under it).
            float const grow = look().roomScale();
            // While BIG BRRRR plays, the window flickers and shakes with the
            // drop's bass (BigBrrrManager's level, 0 to 1).
            auto* brrr = BigBrrrManager::get();
            float const bass = brrr->enabled ? brrr->getBassLevel() : 0.f;
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha,
                                1.f - 0.6f * bass * std::clamp(brrr->flickerIntensity, 0.f, 1.f));
#if defined(GEODE_IS_MOBILE)
            // A phone: the window fills the screen inside the notch and the
            // rounded corners, every frame, and can't be dragged or resized
            // off it (BIG BRRRR's shake still moves it, from that spot).
            (void)io;
            ImVec2 areaMin, areaMax;
            touch::screenArea(&areaMin, &areaMax);
            ImGui::SetNextWindowPos(ImVec2(areaMin.x + g_brrrOffset.x, areaMin.y + g_brrrOffset.y), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(areaMax.x - areaMin.x, areaMax.y - areaMin.y), ImGuiCond_Always);
            ImGuiWindowFlags const fit = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize;
#else
            // 720 x 500 in the middle the first time it opens in a launch
            // (nothing keeps where it was: there's no imgui.ini), but never
            // bigger than the game's window: in a short one (764 x 430 on
            // 2026-11-02) it hung 35 px off the top and the bottom. Nor can
            // it be resized past the game's window, and it moves back inside
            // if that shrinks under it (after Begin, below).
            // GucciBot (2026-12-22): past 1.40x Text size the first and the
            // least size grow with the text (`grow`), still never past the
            // game's window.
            ImVec2 const room(std::max(1.f, io.DisplaySize.x - 2.f * kMenuMargin),
                              std::max(1.f, io.DisplaySize.y - 2.f * kMenuMargin));
            ImVec2 const least(std::min(menufit::kLeastW * grow, room.x), std::min(menufit::kLeastH * grow, room.y));
            ImGui::SetNextWindowSize(
                ImVec2(std::min(menufit::kFirstW * grow, room.x), std::min(menufit::kFirstH * grow, room.y)),
                ImGuiCond_FirstUseEver);
            // That's for a launch's first open. When Text size changes after
            // it, across or past 1.40x, the window grows or shrinks with the
            // text and stays inside the game's window; at 1.40x and under
            // it's exactly as it was before (ui/menu_fit.hpp). `grow` changes
            // once the slider is let go (Look::settledTextScale), so the
            // window never moves under the held slider.
            std::optional<menufit::Place> menuNow;
            if (ImGuiWindow const* was = ImGui::FindWindowByName("GucciBot##menu"))
                menuNow = menufit::Place{{was->Pos.x - g_brrrOffset.x, was->SizeFull.x},
                                         {was->Pos.y - g_brrrOffset.y, was->SizeFull.y}};
            auto const menuTo = g_menuFit.step(menuNow, io.DisplaySize.x, io.DisplaySize.y, grow);
            if (menuTo)
                ImGui::SetNextWindowSize(ImVec2(menuTo->x.size, menuTo->y.size), ImGuiCond_Always);
            // In the middle the first time, and again once after Center the
            // menu (Settings > Look); a test's move puts it where it's told.
            // BIG BRRRR's shake rides on top of either, as on a drag.
            if (g_menuMoveTo) {
                ImGui::SetNextWindowPos(ImVec2(g_menuMoveTo->x + g_brrrOffset.x, g_menuMoveTo->y + g_brrrOffset.y),
                                        ImGuiCond_Always);
                g_menuMoveTo.reset();
            } else if (std::exchange(g_centerMenu, false)) {
                ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f + g_brrrOffset.x,
                                               io.DisplaySize.y * 0.5f + g_brrrOffset.y),
                                        ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            } else if (menuTo) {
                ImGui::SetNextWindowPos(ImVec2(menuTo->x.at + g_brrrOffset.x, menuTo->y.at + g_brrrOffset.y),
                                        ImGuiCond_Always);
            } else {
                ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_FirstUseEver,
                                        ImVec2(0.5f, 0.5f));
            }
            ImGui::SetNextWindowSizeConstraints(least, room);
            ImGuiWindowFlags const fit = ImGuiWindowFlags_None;
#endif
            bool open = true;
            if (!ImGui::Begin("GucciBot##menu", &open, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                                                          ImGuiWindowFlags_NoScrollbar | fit)) {
                ImGui::End();
                ImGui::PopStyleVar();
                return;
            }
            {
                ImVec2 const at = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
                g_menuFoot = ImVec2(at.x + size.x * 0.5f, at.y + size.y);
            }
#if !defined(GEODE_IS_MOBILE)
            // Inside the game's window on the first frame of a launch and
            // whenever that window changes size; a drag in between is left
            // alone. Measured without BIG BRRRR's shake, which rides on top.
            if (io.DisplaySize.x != g_menuFitFor.x || io.DisplaySize.y != g_menuFitFor.y) {
                g_menuFitFor = io.DisplaySize;
                ImVec2 const pos = ImGui::GetWindowPos();
                ImVec2 const size = ImGui::GetWindowSize();
                ImVec2 const base(pos.x - g_brrrOffset.x, pos.y - g_brrrOffset.y);
                float const maxX = std::max(kMenuMargin, io.DisplaySize.x - kMenuMargin - size.x);
                float const maxY = std::max(kMenuMargin, io.DisplaySize.y - kMenuMargin - size.y);
                ImVec2 const inside(std::round(std::clamp(base.x, kMenuMargin, maxX)),
                                    std::round(std::clamp(base.y, kMenuMargin, maxY)));
                if (inside.x != base.x || inside.y != base.y)
                    ImGui::SetWindowPos(ImVec2(inside.x + g_brrrOffset.x, inside.y + g_brrrOffset.y));
            }
#endif
            // Behind the pages: the page's own picture (the JMF sky), else the
            // theme's scene, else its snow.
            int const backdropFrom = ImGui::GetWindowDrawList()->VtxBuffer.Size;
            if (Backdrop const backdrop = kPages[g_page].backdrop ? kPages[g_page].backdrop : sceneBackdrop())
                backdrop();
            else if (themes::active().snow && look().effects)
                drawSnow();
            MenuSeeThrough::fade(ImGui::GetWindowDrawList(), backdropFrom);
            ImVec2 offset{0.f, 0.f};
            if (brrr->enabled) {
                double const t = ImGui::GetTime();
                // Counted again whenever the song starts over while it stays
                // on (a new theme's song, Start at the drop switched).
                if (!g_brrrWasOn || brrr->starts() != g_brrrStarts) {
                    g_brrrStart = t;
                    g_brrrStarts = brrr->starts();
                }
                if (brrr->shakeEnabled) {
                    offset.x += bass * 14.f * static_cast<float>(std::sin(t * 91.0));
                    offset.y += bass * 14.f * static_cast<float>(std::cos(t * 73.0));
                } else {
                    // Without the shake, the bob: a hop between beats that
                    // lands on each one, counted from the drop. Playback
                    // starts there, or (Start at the drop off) the drop's
                    // time before it, at the song's start.
                    constexpr double kPi = 3.14159265358979323846;
                    double const sinceDrop = (t - g_brrrStart) + brrr->startedAtSec() - brrr->dropAtSec();
                    double const beats = sinceDrop * BigBrrrManager::kBpm() / 60.0;
                    offset.y -= (10.f + 8.f * bass) * static_cast<float>(std::abs(std::sin(kPi * beats)));
                }
            }
            g_brrrWasOn = brrr->enabled;
            // Whole pixels only: ImGui truncates window positions, so moving
            // by fractions lost a little every frame and walked the window up
            // and to the left.
            offset = ImVec2(std::round(offset.x), std::round(offset.y));
            if (offset.x != g_brrrOffset.x || offset.y != g_brrrOffset.y) {
                ImVec2 const p = ImGui::GetWindowPos();
                ImGui::SetWindowPos(ImVec2(p.x - g_brrrOffset.x + offset.x, p.y - g_brrrOffset.y + offset.y));
                g_brrrOffset = offset;
            }

            // Sidebar
            ImGui::BeginChild("##side", ImVec2(pages::sidebarWidth(), 0.f), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoScrollbar);
            // GucciBot (2026-12-22): past 1.40x Text size everything in it but
            // Close scrolls as one (the wheel, its scrollbar, a finger). At
            // 2.00x the theme's name, its line and the pages are taller than a
            // 720-pixel game window, and on a phone the names above the list
            // left it two rows. At 1.40x and under it's as it was.
            bool const roomy = grow > 1.f;
#if defined(GEODE_IS_MOBILE)
            constexpr ImGuiWindowFlags kListFlags = ImGuiWindowFlags_NoScrollbar;  // dragged, as the page list is
#else
            constexpr ImGuiWindowFlags kListFlags = ImGuiWindowFlags_None;
#endif
            if (roomy)
                ImGui::BeginChild("##sidelist", ImVec2(0.f, -(ImGui::GetFrameHeightWithSpacing() + 6.f)),
                                  ImGuiChildFlags_None, kListFlags);
            // The page you're on is brought into its view when it changes, or
            // the list's size does.
            bool showPage = false;
            if (roomy) {
                static int s_page = -1;
                static float s_height = 0.f;
                float const height = ImGui::GetWindowHeight();
                showPage = s_page != g_page || s_height != height || ImGui::IsWindowAppearing();
                s_page = g_page;
                s_height = height;
            }
            // The JMF page is JMF's own: the theme's name, subtitle, brand tag
            // and page quote stay off it (Nigel, 2026-10-30; polish item 45).
            // Keyed on the page, not on its look: JupiterBot wears that look on
            // every page, and its words show on all the others.
            bool const jmfPage = kPages[g_page].draw == pages::jupiterTrainer;
            bool const themeWords = !jmfPage;
            // GucciBot (2026-12-20): off it, but they keep their room, drawn
            // see-through: leaving them out made the page list jump up a row
            // and a half when the page opened, so the next click hit the page
            // below the one aimed at (DenisGMD, 12-18: "buttons offset when you
            // click on jmf trainer"). The version stays where it always is.
            if (jmfPage)
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.f);
            sidebarName(pal);
            {
                UseFont f(Font::Small);
                ImGui::PushStyleColor(ImGuiCol_Text, pal.muted);
                // The theme's subtitle, then the version.
                if (!themes::active().subtitle.empty())
                    ImGui::TextWrapped("%s", themes::active().subtitle.c_str());
                if (jmfPage)
                    ImGui::PopStyleVar();
                ImGui::TextUnformatted(MOD_VERSION);
                ImGui::PopStyleColor();
            }
            kit::Gap(0.6f);
#if defined(GEODE_IS_MOBILE)
            // On a phone the page list is taller than the screen: it scrolls
            // (by dragging, ui/touch.cpp) above a Close button that stays in
            // sight, and its rows are taller for a finger.
            float const rowH = std::round(34.f * grow);
            if (!roomy)
                ImGui::BeginChild("##pages", ImVec2(0.f, -(ImGui::GetFrameHeightWithSpacing() + 6.f)),
                                  ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
#else
            float const rowH = std::round(26.f * grow);
#endif
            for (int i = 0; i < kPageCount; ++i) {
                if (kPages[i].hidden && kPages[i].hidden())
                    continue;
                bool const selected = g_page == i;
                ImVec2 const a = ImGui::GetCursorScreenPos();
                // Under the JMF look (JupiterBot, the JMF page) the page you're
                // on is lit like a window in its skyline: the accent, solid,
                // with dark words and its light round it. Its usual highlight
                // is a see-through accent, grey over that indigo.
                bool const lit = selected && pal.solidTints;
                // A scene's own frame for it (SolarBot's: her gold, edged in
                // orange, round the card's fill, the name in gold a little in
                // from the frame and her blue gem at its end), over the row's
                // highlight (the Selectable's: half the row gap above and below).
                bool const framed = selected && !lit && pal.pageFrame.on;
                if (framed) {
                    auto const& frame = pal.pageFrame;
                    auto* dl = ImGui::GetWindowDrawList();
                    float const gap = ImGui::GetStyle().ItemSpacing.y;
                    ImVec2 const f0(a.x, a.y - std::floor(gap * 0.5f));
                    ImVec2 const f1(a.x + ImGui::GetContentRegionAvail().x, a.y + rowH + (gap - std::floor(gap * 0.5f)));
                    if (pal.surface.w >= 1.f) {
                        dl->AddRectFilled(f0, f1, u32(frame.outer), pal.radius);
                        dl->AddRectFilled(ImVec2(f0.x + 1.f, f0.y + 1.f), ImVec2(f1.x - 1.f, f1.y - 1.f), u32(frame.inner), pal.radius);
                    } else {
                        // Menu opacity under 100%: the card fill is see-through,
                        // so the frame is drawn as its two rings (filled, her
                        // gold showed through the fill, under the gold name).
                        dl->AddRect(f0, f1, u32(frame.outer), pal.radius, 0, 1.f);
                        dl->AddRect(ImVec2(f0.x + 1.25f, f0.y + 1.25f), ImVec2(f1.x - 1.25f, f1.y - 1.25f), u32(frame.inner),
                                    pal.radius, 0, 1.5f);
                    }
                    dl->AddRectFilled(ImVec2(f0.x + 2.5f, f0.y + 2.5f), ImVec2(f1.x - 2.5f, f1.y - 2.5f), u32(pal.surface), pal.radius);
                    ImVec2 const gem(f1.x - 14.f, (f0.y + f1.y) * 0.5f);
                    auto const diamond = [&](float halfH, float halfW, ImU32 color) {
                        dl->AddQuadFilled(ImVec2(gem.x, gem.y - halfH), ImVec2(gem.x + halfW, gem.y), ImVec2(gem.x, gem.y + halfH),
                                          ImVec2(gem.x - halfW, gem.y), color);
                    };
                    diamond(6.f, 4.4f, u32(frame.inner));
                    diamond(4.2f, 2.9f, u32(frame.gem));
                    dl->AddText(ImVec2(a.x + 8.f, a.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f), u32(frame.ink),
                                kPages[i].title);
                    // The Selectable keeps its name (what reads the menu reads
                    // it), unseen; and no highlight of its own.
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.f, 0.f, 0.f, 0.f));
                    for (ImGuiCol slot : {ImGuiCol_Header, ImGuiCol_HeaderHovered, ImGuiCol_HeaderActive})
                        ImGui::PushStyleColor(slot, ImVec4(0.f, 0.f, 0.f, 0.f));
                }
                if (lit) {
                    ImVec2 const b(a.x + ImGui::GetContentRegionAvail().x, a.y + rowH);
                    auto* dl = ImGui::GetWindowDrawList();
                    for (int k = 3; k >= 1; --k) {
                        float const spread = 1.5f * static_cast<float>(k);
                        dl->AddRectFilled(ImVec2(a.x - spread, a.y - spread), ImVec2(b.x + spread, b.y + spread),
                                          u32(pal.accent, 0.07f), 4.f + spread);
                    }
                    dl->AddRectFilled(a, b, u32(pal.accent), 4.f);
                    ImGui::PushStyleColor(ImGuiCol_Text, pal.onAccent);
                    for (ImGuiCol slot : {ImGuiCol_Header, ImGuiCol_HeaderHovered, ImGuiCol_HeaderActive})
                        ImGui::PushStyleColor(slot, ImVec4(0.f, 0.f, 0.f, 0.f));
                }
                if (ImGui::Selectable(kPages[i].title, selected, ImGuiSelectableFlags_None, ImVec2(0.f, rowH)))
                    g_page = i;
                if (selected && showPage)
                    ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY | ImGuiScrollFlags_NoScrollParent);
                if (lit || framed)
                    ImGui::PopStyleColor(4);
                if (selected && !lit && !framed) {
                    float const inset = (rowH - std::round(18.f * grow)) * 0.5f;  // an 18-unit bar, centred on the row
                    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(a.x - 4.f, a.y + inset),
                                                              ImVec2(a.x - 1.f, a.y + (rowH - inset)), u32(pal.accent), 1.5f);
                }
            }
#if defined(GEODE_IS_MOBILE)
            if (!roomy)
                ImGui::EndChild();
#endif
            float const closeY = ImGui::GetWindowHeight() - ImGui::GetFrameHeight() - 6.f;
            if (auto const& brand = themes::active().brand; themeWords && !brand.empty()) {
                UseFont f(Font::Strong);
                // Under the pages: above Close, or (roomy) at the end of what scrolls.
                float const brandY =
                    (roomy ? ImGui::GetWindowHeight() : closeY) - ImGui::GetTextLineHeightWithSpacing() - 2.f;
                if (brandY > ImGui::GetCursorPosY())
                    ImGui::SetCursorPosY(brandY);
                ImGui::PushStyleColor(ImGuiCol_Text, pal.accent);
                ImGui::TextUnformatted(brand.c_str());
                ImGui::PopStyleColor();
            }
            if (roomy)
                ImGui::EndChild();
            if (closeY > ImGui::GetCursorPosY())
                ImGui::SetCursorPosY(closeY);
            if (kit::Button("Close", Tone::Muted, -1.f))
                open = false;
            ImGui::EndChild();

            ImGui::SameLine();

            // Page
            // The page's title with the search box at the end of its line,
            // held above the page (it doesn't scroll away, so the box is
            // always there), then the page in its own scrolling child.
            ImGui::BeginGroup();
            {
                float const titleY = ImGui::GetCursorPosY();
                float titleH = 0.f;
                {
                    UseFont f(Font::Display);
                    ImGui::TextUnformatted(kPages[g_page].title);
                    titleH = ImGui::GetItemRectSize().y;
                }
                float const after = ImGui::GetCursorPosY();
                float const boxW =
                    std::round(std::clamp(ImGui::GetContentRegionAvail().x * 0.42f, 120.f * grow, 240.f * grow));
                ImGui::SameLine();
                float const room = ImGui::GetContentRegionAvail().x;
                if (roomy && room < 100.f * grow) {
                    // A long title on a narrow page (a tablet) leaves the box
                    // no room at the end of its line: under it instead.
                    ImGui::NewLine();
                    search::field(kit::Avail());
                } else {
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, room - boxW));
                    ImGui::SetCursorPosY(titleY + std::max(0.f, (titleH - ImGui::GetFrameHeight()) * 0.5f));
                    search::field(std::min(boxW, std::max(80.f * grow, room)));
                    ImGui::SetCursorPosY(std::max(after, ImGui::GetCursorPosY()));
                }
            }
            ImGui::BeginChild("##page", ImVec2(0.f, 0.f));
            // Every page shares this one child, so ImGui kept the last page's
            // scroll: from the Pathfinder scrolled down to Start, Calculate
            // opened with its own button above the view (11-16 new-user
            // pass). Another page starts at its top. A search result picked
            // onto a new page still scrolls to it: its jump sets the scroll
            // later in this frame, and the later one wins.
            {
                static int s_drawnPage = -1;
                if (g_page != s_drawnPage) {
                    if (s_drawnPage >= 0)
                        ImGui::SetScrollY(0.f);
                    s_drawnPage = g_page;
                }
            }
            // The theme's words under every page's title (Nigel, 2026-10-18:
            // "add labels everywhere with the cool quote stuff"). A theme has
            // three quotes (the old menu's Replay, Tools and Credits pages);
            // here the pages take turns with them.
            {
                auto const& q = themes::quote(themes::active(), static_cast<themes::Slot>(g_page % themes::kSlotCount));
                if (themeWords && !q.text.empty()) {
                    UseFont f(Font::Small);
                    ImGui::PushStyleColor(ImGuiCol_Text, pal.muted);
                    std::string const line = q.by.empty() ? q.text : q.text + "  " + q.by;
                    ImGui::TextWrapped("%s", line.c_str());
                    ImGui::PopStyleColor();
                }
            }
            statusBar();
            kit::Gap(0.3f);
            if (search::showing()) {
                // What the box finds, where the page would be.
                search::results();
            } else {
                // A result just picked is found, scrolled to and lit up as
                // the page draws.
                search::livePageBegin(kPages[g_page].title);
                kPages[g_page].draw();
                search::livePageEnd();
            }
            ImGui::EndChild();
            ImGui::EndGroup();

            ImGui::End();
            ImGui::PopStyleVar();
            if (!open)
                setOpen(false);
        }

        // The Windows layout (ui/layout.hpp; Settings > Look > Layout): a bar
        // across the top with the theme's name, the status chips, the search
        // box and a button per page, and every card of each page shown there
        // in a window of its own (the kit puts it there). Pages draw exactly
        // as in drawMain; only where their cards go differs.
        void drawWindows() {
            // A search result picked last frame: its page, shown.
            if (auto const picked = search::takePick())
                for (int i = 0; i < kPageCount; ++i)
                    if (kPages[i].title == *picked && !(kPages[i].hidden && kPages[i].hidden())) {
                        g_page = i;
                        layout::setShown(kPages[i].title, true);
                        break;
                    }
            // The page changed some other way (Assistant Access, the layout
            // just put on): shown too.
            static int s_seenPage = -1;
            if (g_page != s_seenPage) {
                s_seenPage = g_page;
                layout::setShown(kPages[g_page].title, true);
            }
            auto const& pal = look().pal;
            ImGuiIO const& io = ImGui::GetIO();
            ImGuiStyle const& style = ImGui::GetStyle();
            bool open = true;

            // The bar
            // Past 1.40x Text size the bar, its search box and the results
            // grow with the text (Look::roomScale).
            float const grow = look().roomScale();
            float const barW = std::round(std::max(200.f, std::min(io.DisplaySize.x - 2.f * kMenuMargin, 1040.f * grow)));
            ImGui::SetNextWindowPos(ImVec2(std::round(io.DisplaySize.x * 0.5f), kMenuMargin), ImGuiCond_Always,
                                    ImVec2(0.5f, 0.f));
            ImGui::SetNextWindowSize(ImVec2(barW, 0.f), ImGuiCond_Always);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.f, 7.f));
            bool const barDrawn = ImGui::Begin("###gucci_bar", nullptr,
                                               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
                                                   ImGuiWindowFlags_NoFocusOnAppearing);
            ImGui::PopStyleVar();
            ImGuiWindow* bar = ImGui::GetCurrentWindow();
            if (barDrawn) {
                {
                    UseFont f(Font::Strong);
                    ImGui::PushStyleColor(ImGuiCol_Text, pal.accent);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(themes::active().name.c_str());
                    ImGui::PopStyleColor();
                }
                ImGui::SameLine();
                statusBar();
                // The search box, Pages and Close at the end of the line (or
                // on a line of their own when it's too short).
                auto const buttonW = [&](const char* label) {
                    return ImGui::CalcTextSize(label).x + style.FramePadding.x * 2.f;
                };
                float const boxW = std::round(std::clamp(ImGui::GetContentRegionAvail().x * 0.3f, 130.f * grow, 240.f * grow));
                float const tail = boxW + buttonW("Pages") + buttonW("Close") + style.ItemSpacing.x * 2.f;
                ImGui::SameLine();
                float const room = ImGui::GetContentRegionAvail().x;
                if (room >= tail)
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + room - tail);
                else
                    ImGui::NewLine();
                search::menuFocused(layout::ownsFocus());
                search::field(boxW);
                ImGui::SameLine();
                if (kit::Button("Pages", Tone::Muted))
                    layout::setWindows(false);
                ImGui::SameLine();
                if (kit::Button("Close", Tone::Muted))
                    open = false;
                // A button per page the sidebar lists: lit while its windows
                // show; a click shows or hides them.
                float const right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
                bool first = true;
                for (int i = 0; i < kPageCount; ++i) {
                    if (kPages[i].hidden && kPages[i].hidden())
                        continue;
                    const char* title = kPages[i].title;
                    bool const on = layout::shown(title);
                    if (!first && ImGui::GetItemRectMax().x + style.ItemSpacing.x + buttonW(title) <= right)
                        ImGui::SameLine();
                    first = false;
                    if (kit::Button(title, on ? Tone::Accent : Tone::Plain)) {
                        layout::setShown(title, !on);
                        if (!on) {
                            g_page = i;
                            s_seenPage = i;
                        }
                    }
                }
            }
            float const barBottom = bar->Pos.y + bar->Size.y;
            float const barRight = bar->Pos.x + bar->Size.x;
            ImGui::End();

            // What the search box finds, under the bar at its right end.
            if (search::showing()) {
                float const w = std::round(std::min(380.f * grow, io.DisplaySize.x - 2.f * kMenuMargin));
                ImGui::SetNextWindowPos(ImVec2(std::max(kMenuMargin, barRight - w), barBottom + 6.f), ImGuiCond_Always);
                ImGui::SetNextWindowSize(ImVec2(w, 0.f), ImGuiCond_Always);
                ImGui::SetNextWindowSizeConstraints(
                    ImVec2(w, 0.f), ImVec2(w, std::max(120.f, io.DisplaySize.y - barBottom - 6.f - kMenuMargin)));
                if (ImGui::Begin("###gucci_search_results", nullptr,
                                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                                     ImGuiWindowFlags_NoFocusOnAppearing))
                    search::results();
                ImGui::End();
            }

            // Every shown page's cards, in the sidebar's order, tiled from
            // under the bar. A result just picked is found, brought forward
            // and lit up as its page draws.
            layout::frameBegin(barBottom + 8.f);
            search::setFreeWindows(true);
            std::string const jumpPage = search::jumpPage();
            bool jumpDrawn = false;
            for (int i = 0; i < kPageCount; ++i) {
                if ((kPages[i].hidden && kPages[i].hidden()) || !layout::shown(kPages[i].title))
                    continue;
                PageLook const pageLook(kPages[i].draw == pages::jupiterTrainer);
                layout::pageBegin(kPages[i].title);
                bool const live = jumpPage == kPages[i].title;
                if (live) {
                    search::livePageBegin(kPages[i].title);
                    jumpDrawn = true;
                }
                switchkeys::page(kPages[i].title);
                kPages[i].draw();
                switchkeys::page(nullptr);
                if (live)
                    search::livePageEnd();
                layout::pageEnd();
            }
            // The picked page isn't showing (hidden again): the jump ends.
            if (!jumpPage.empty() && !jumpDrawn) {
                search::livePageBegin("");
                search::livePageEnd();
            }
            search::setFreeWindows(false);
            layout::frameEnd();
            // The bar and the results stay in front of the cards.
            for (const char* name : {"###gucci_bar", "###gucci_search_results"})
                if (ImGuiWindow* w = ImGui::FindWindowByName(name); w && w->WasActive)
                    ImGui::BringWindowToDisplayFront(w);
            if (!open)
                setOpen(false);
        }

        // ------------------------------------------------------- Compact Mode
        //
        // GucciBot (2026-12-22): tabs, Juice's suggestion for 2.1. The small
        // window has one for Calculate, one for Render and one for practice
        // beside the first, each with only what's wanted in the middle of a
        // level. Their rows are the full pages' own, drawn without the hints,
        // so a switch does the same, and grays out the same, in both.

        // The first tab: the quick controls while you play. The mode, a saved
        // macro to load, its name, Save and Calculate, the tick rate and
        // speed, and frame stepping in a level. Everything acts as it does in
        // the full menu.
        void compactMacro() {
            auto* gb = GucciEngine::get();
            int mode = gb->isRecording() ? 1 : gb->isPlaying() ? 2 : 0;
            const char* modes[] = {"Off", "Rec", "Play"};
            {
                kit::LegitGate gate;  // Off only while Legit only is on
                if (kit::Choice("mode", &mode, modes, 3))
                    gb->setModeFromMenu(mode == 1   ? GucciEngine::Mode::Recording
                                        : mode == 2 ? GucciEngine::Mode::Playing
                                                    : GucciEngine::Mode::Idle);
            }
            // A saved macro, loaded as a click in the Saved macros list
            // loads it (not while recording). One entry per file, tagged
            // with its theme as the list is: a name saved under two
            // themes is two entries, each loading its own file.
            auto const& files = gb->storedMacroFiles;
            auto const loadedExt = gb->replayName.empty()
                                       ? std::string()
                                       : gucci::pathToString(gb->replay.getCurrentPath().extension());
            std::vector<std::string> labels;
            labels.reserve(files.size());
            int pick = -1;
            for (auto const& [name, ext] : files) {
                if (name == gb->replayName && ext == loadedExt)
                    pick = static_cast<int>(labels.size());
                labels.push_back(pages::macroFileLabel(name, ext));
            }
            ImGui::BeginDisabled(gb->isRecording() || pages::macroLoadLock());
            if (kit::Dropdown("macro", &pick, labels, labels.empty() ? "No saved macros" : "Load a saved macro") &&
                pick >= 0 && pick < static_cast<int>(files.size())) {
                auto const [name, ext] = files[static_cast<size_t>(pick)];
                loadMacroByName(name, ext);
            }
            ImGui::EndDisabled();
            kit::InputText("name", &gb->replayName, "macro name");
            float const half = (kit::Avail() - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
            char const* const needs = saveNeeds();
            ImGui::BeginDisabled(needs != nullptr);
            if (kit::Button("Save", Tone::Accent, half))
                saveLoadedMacro();
            ImGui::EndDisabled();
            saveQuestion();
            ImGui::SameLine();
            ImGui::BeginDisabled(!PlayLayer::get() || gb->replay.m_actionAtom.empty() || legit::on());
            if (kit::Button("Calculate", Tone::Plain, -1.f))
                startCalculate();
            ImGui::EndDisabled();
            saveNeedsRow(needs);
            saveNoteRow();
            // Nigel (2026-11-12): Compact Mode's quick controls, in his
            // order: tick rate, speed, hitboxes, Show Trajectory, then the
            // frame stepper. Both switches are cheats (grayed out under
            // Legit only) and save the same keys as their full rows.
            speedRows(false);
            {
                kit::LegitGate gate;
                if (kit::SwitchRow("Show hitboxes", nullptr, &gb->showHitboxes))
                    Mod::get()->setSavedValue<bool>("hack_hitboxes", gb->showHitboxes);
                if (kit::SwitchRow("Show Trajectory", nullptr, &gb->pathPreview))
                    Mod::get()->setSavedValue<bool>("hack_trajectory", gb->pathPreview);
            }
            if (PlayLayer::get())
                stepButtons(true);
        }

        void compactCalculate() {
            pages::calculateCompact();
            if (PlayLayer::get())
                stepButtons(true);
        }

        void compactRender() {
            renderPlatformNote();
            renderRunRows(true);
            renderSizeRows();
            renderNameRow(false);
            renderAudioRow();
        }

        // What helps while practicing a level. The last three show the loaded
        // macro.
        void compactPractice() {
            gameSpeedRow(false);
            noclipRow(false);
            instantRespawnRow(false);
            practiceRangeRow(false);
            macroPathRow(false);
            pages::clickIndicatorsCompact();
        }

        struct CompactTab {
            const char* name;  // shown, and saved (ui_compact_tab)
            void (*draw)();
            void (*page)();  // the page Full menu opens from it (Nigel, 2026-12-22)
        };
        const CompactTab kCompactTabs[] = {
            {"Macro", compactMacro, pageMacro},
            {"Calculate", compactCalculate, pages::calculate},
            {"Render", compactRender, pageRender},
            {"Practice", compactPractice, pageHacks},  // where most of its rows are
        };
        constexpr int kCompactTabCount = static_cast<int>(std::size(kCompactTabs));

        int compactTabNamed(std::string const& name) {
            for (int i = 0; i < kCompactTabCount; ++i)
                if (name == kCompactTabs[i].name)
                    return i;
            return 0;
        }

        const char* compactTabName() {
            return kCompactTabs[g_compactTab].name;
        }

        // The next tab (1) or the one before (-1), round from the last to the
        // first. Saved at once, as Compact Mode's own switch is.
        void stepCompactTab(int by) {
            g_compactTab = (g_compactTab + by + kCompactTabCount) % kCompactTabCount;
            Mod::get()->setSavedValue<std::string>("ui_compact_tab", compactTabName());
        }

        // Which tab this is, between an arrow to the one before and one to the
        // next (phones have no keyboard for the hotkeys). How far to go: 0
        // unless one was clicked.
        int compactHeader() {
            ImVec2 const start = ImGui::GetCursorPos();
            float const wide = kit::Avail();
            float const arrow = ImGui::GetFrameHeight();
#if defined(GEODE_IS_MOBILE)
            // No tip on a phone: a tap would leave it up over the rows below.
            auto const tip = [](const char*, int) {};
#else
            auto const tip = [](const char* what, int hotkey) {
                if (ImGui::IsItemHovered())
                    kit::Tooltip("%s", hotkey ? fmt::format("{} ({})", what, keyName(hotkey)).c_str() : what);
            };
#endif
            int by = 0;
            if (kit::Arrow("##prev", ImGuiDir_Left, "Previous tab"))
                by = -1;
            tip("Previous tab", g_keys.onCompactPrev);
            {
                UseFont f(Font::Strong);
                const char* const name = compactTabName();
                ImVec2 const size = ImGui::CalcTextSize(name);
                ImGui::SetCursorPos(ImVec2(start.x + (wide - size.x) * 0.5f, start.y + (arrow - size.y) * 0.5f));
                kit::Label(name);
            }
            ImGui::SetCursorPos(ImVec2(start.x + wide - arrow, start.y));
            if (kit::Arrow("##next", ImGuiDir_Right, "Next tab"))
                by = 1;
            tip("Next tab", g_keys.onCompactNext);
            return by;
        }

        void drawCompact() {
            g_compactFrame = ImGui::GetFrameCount();
            // GucciBot (2026-12-22): a phone's screen is 400 units tall, and a
            // game's window on a PC can be as short. From 60 down, the taller
            // tabs ended below it, and Full menu, their last row, couldn't be
            // reached however far they scrolled. So the window is only as tall
            // as the room under its top, wherever it's dragged, and on such a
            // screen it starts at the top. The limit holds on a taller one too:
            // at Text size 1.4 a tab can be taller than a 600 tall game window.
            ImVec2 areaMin(12.f, 6.f);
            ImVec2 areaMax(ImGui::GetIO().DisplaySize.x - 6.f, ImGui::GetIO().DisplaySize.y - 6.f);
#if defined(GEODE_IS_MOBILE)
            touch::screenArea(&areaMin, &areaMax);  // inside the notch
#endif
            // Past 1.40x Text size the tabs are taller with the text (Look::
            // roomScale), so a screen counts as short sooner: at 2.00x the
            // tallest tab fits a 720 tall window from the top, not from 60.
            bool const shortScreen = areaMax.y - areaMin.y < 560.f * look().roomScale();
            ImVec2 const place(areaMin.x, shortScreen ? areaMin.y : 60.f);
            ImGui::SetNextWindowPos(place, ImGuiCond_FirstUseEver);
            ImGuiWindow const* const drawn = ImGui::FindWindowByName("###compact");
            float const room = areaMax.y - (drawn ? drawn->Pos.y : place.y);
            // Past 1.40x Text size it's wider, as the text is, but never wider
            // than the screen. When that changes while it's open, it's moved in
            // from the screen's right edge as much as it grew (and to the top,
            // from its own place on a screen short for it now), and back to
            // where it was once it's narrow again, unless it was dragged since.
            float const width = std::min(260.f * look().roomScale(), std::max(260.f, areaMax.x - areaMin.x));
            if (drawn && std::fabs(drawn->SizeFull.x - std::floor(width)) >= 1.f) {
                static std::optional<ImVec2> s_from;  // where it was before it was moved ...
                static ImVec2 s_to;                   // ... to here
                ImVec2 at = drawn->Pos;
                if (s_from && std::fabs(at.x - s_to.x) < 1.f && std::fabs(at.y - s_to.y) < 1.f)
                    at = *s_from;
                s_from.reset();
                if (width > 260.f) {
                    ImVec2 const in(std::min(at.x, std::floor(std::max(areaMin.x, areaMax.x - width))),
                                    shortScreen && std::fabs(at.y - 60.f) < 1.f ? areaMin.y : at.y);
                    if (in.x != at.x || in.y != at.y) {
                        s_from = at;
                        s_to = at = in;
                    }
                }
                ImGui::SetNextWindowPos(at, ImGuiCond_Always);
            }
            ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.f), ImVec2(width, std::max(160.f, room)));
            ImGui::SetNextWindowSize(ImVec2(width, 0.f), ImGuiCond_Always);
            bool open = true;
            // The title bar shows the name (GBot's while disguised); after
            // "###" the id stays the same, so a new name isn't a new window.
            // No search box here (Nigel, 2026-11-15: "i dont really like
            // search in compact mode"): it lives on the full menu's pages.
            if (ImGui::Begin(fmt::format("{}###compact", brandName()).c_str(), &open, ImGuiWindowFlags_NoCollapse)) {
                int const by = compactHeader();
                kCompactTabs[g_compactTab].draw();
                if (kit::Button("Full menu", Tone::Plain, -1.f)) {
                    for (int i = 0; i < kPageCount; ++i)
                        if (kPages[i].draw == kCompactTabs[g_compactTab].page)
                            g_page = i;
                    setCompactMode(false);
                }
                if (by)
                    stepCompactTab(by);
            }
            ImGui::End();
            if (!open)
                setOpen(false);
        }

        // Compact Mode's window is on screen with nothing over it that wants
        // the keys (a question box, like Save's): its tab hotkeys act.
        bool compactListens() {
            if (!g_open || !g_compact || !ImGui::GetCurrentContext())
                return false;
            // Drawn in the last frame, or in this one: a video over the menu,
            // or GucciBot switched off, draws something else in its place.
            return ImGui::GetFrameCount() - g_compactFrame <= 1 && !ImGui::GetTopMostPopupModal();
        }

        // ------------------------------------------------------------ overlay

        // GucciBot (2026-12-22): past 1.40x Text size a box in the corner over
        // the level wraps its line before it runs off the screen; at 1.40x and
        // under it's one line, as it was.
        struct BoxWrap {
            BoxWrap() {
                ImGui::PushTextWrapPos(look().roomScale() > 1.f ? ImGui::GetIO().DisplaySize.x - 34.f : -1.f);
            }
            ~BoxWrap() {
                ImGui::PopTextWrapPos();
            }
            BoxWrap(BoxWrap const&) = delete;
            BoxWrap& operator=(BoxWrap const&) = delete;
        };

        // The Classic Pathfinder while it searches. With "Hide the search" on
        // (the default), the level is covered and only the result is worth
        // watching; off, a corner box like Absense's, so the level shows.
        void drawClassicSearch(Pathfinder* pf) {
            ImGuiIO const& io = ImGui::GetIO();
            ImGuiWindowFlags const boxFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                              ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                              ImGuiWindowFlags_NoNav;
            if (!pf->hideSearch) {
                ImGui::SetNextWindowPos(ImVec2(10.f, 10.f), ImGuiCond_Always);
                ImGui::SetNextWindowBgAlpha(overLevelAlpha(0.6f));
                if (ImGui::Begin("##classicPathfinderBox", nullptr, boxFlags | ImGuiWindowFlags_NoInputs)) {
                    UseFont f(Font::Small);
                    BoxWrap const wrap;
                    ImGui::Text("Pathfinder: %s  |  %d runs  |  best %.1f%%", pf->stage.c_str(), pf->runs, pf->bestPct);
                }
                ImGui::End();
                return;
            }
            ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0.f, 0.f), io.DisplaySize, IM_COL32(6, 6, 10, 238));
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                                    ImVec2(0.5f, 0.5f));
            // Wider with the text past 1.40x Text size, as far as the screen.
            float const grow = look().roomScale();
            float const widest = grow > 1.f ? std::max(320.f, std::min(520.f * grow, io.DisplaySize.x - 16.f)) : 520.f;
            ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(320.f * grow, widest), 0.f), ImVec2(widest, FLT_MAX));
            if (ImGui::Begin("##classicPathfinderCover", nullptr, boxFlags)) {
                {
                    UseFont f(Font::Strong);
                    ImGui::TextUnformatted("Pathfinding...");
                }
                kit::Progress(pf->bestPct / 100.f, fmt::format("best {:.1f}%", pf->bestPct).c_str());
                kit::Hint(fmt::format("{}  |  {} runs", pf->stage, pf->runs).c_str());
                if (kit::Button("Cancel", Tone::Bad, -1.f))
                    pf->cancel();
            }
            ImGui::End();
        }

        // Where Calculate's box over the level goes: the top left corner, or
        // to the right of Compact Mode's window while that's there too.
        // GucciBot (2026-12-22): the box lay over the small window's title and
        // its tab arrows, and took their clicks. With no room beside it (a 4:3
        // iPad, a phone with a bigger Menu size) the box goes against the right
        // edge, unless the window was dragged to where the corner covers less.
        ImVec2 calculateBoxPos() {
            ImVec2 const corner(10.f, 10.f);
            ImGuiWindow const* compact = ImGui::FindWindowByName("###compact");
            ImGuiWindow const* box = ImGui::FindWindowByName("##calculateBox");
            if (!compact || !compact->WasActive || !box ||
                !compact->Rect().Overlaps(ImRect(corner, ImVec2(corner.x + box->Size.x, corner.y + box->Size.y))))
                return corner;
            float const beside = compact->Pos.x + compact->Size.x + 8.f;
            float const atEdge = ImGui::GetIO().DisplaySize.x - box->Size.x;
            if (beside <= atEdge)
                return ImVec2(beside, corner.y);
            float const coversAtEdge = compact->Rect().Max.x - atEdge;
            float const coversInCorner = corner.x + box->Size.x - compact->Pos.x;
            return coversAtEdge < coversInCorner ? ImVec2(atEdge, corner.y) : corner;
        }

        void drawOverlay() {
            // Calculate's progress and its Cancel in the level, menu open or
            // not (they were only on the Calculate page).
            if (auto& fw = ::Bot::get()->frameWindow(); fw.running() && PlayLayer::get()) {
                ImGui::SetNextWindowPos(calculateBoxPos(), ImGuiCond_Always);
                ImGui::SetNextWindowBgAlpha(overLevelAlpha(0.7f));
                ImGuiWindowFlags const flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                               ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                               ImGuiWindowFlags_NoNav;
                if (ImGui::Begin("##calculateBox", nullptr, flags)) {
                    UseFont f(Font::Small);
                    float const boxW = 260.f * look().roomScale();  // grown past 1.40x Text size
                    ImGui::ProgressBar(fw.progress(), ImVec2(boxW, 0.f),
                                       fmt::format("Calculate {:.0f}%", fw.progress() * 100.f).c_str());
                    // How long it has run, and a rough guess at the rest: of the
                    // capture while it plays, then of the probing at its own pace
                    // per input (the passes after it aren't counted). GucciBot
                    // (2026-11-18): the probing had no guess at all on a range run
                    // (its inputs are a small part of the macro's, so the old
                    // percentage-based one never passed 5%), and the capture's
                    // guess read as the whole run's (test pass S7).
                    double const elapsed = fw.elapsedSeconds();
                    auto const clock = [](double sec) {
                        int const s = static_cast<int>(sec);
                        return fmt::format("{}:{:02}", s / 60, s % 60);
                    };
                    std::string timing = clock(elapsed) + " so far";
                    float const p = fw.progress();
                    double left = 0.0;
                    bool capped = false;
                    if (fw.middleRunning() && fw.stage() != "capture") {
                        timing += fmt::format(", input {} of {}", fw.progressIndex() + 1, fw.progressTotal());
                    } else if (fw.stage() == "capture") {
                        float const done = p - fw.progressStart();
                        if (done > 0.05f && p < 1.f)
                            timing += ", capture done in about " + clock(elapsed * (1.0 - p) / done);
                    } else if (fw.probeTimeLeft(left, capped)) {
                        timing += capped ? ", the time cap stops it in " + clock(left)
                                         : ", about " + clock(left) + " to go";
                    }
                    if (double const x = fw.speed(); x >= 1.5)
                        timing += fmt::format(", {:.0f}x speed", x);
                    ImGui::TextDisabled("%s", timing.c_str());
                    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + boxW);
                    ImGui::TextUnformatted(fw.status().c_str());
                    // GD 2.2091's own Ignore Damage, seen during this run or
                    // kept from the windows before it (a Continue's, a range
                    // run's): "was on", since it may be off now
                    // (FrameWindowAnalyzer::gdIgnoreDamage).
                    if (fw.gdIgnoreDamage()) {
                        ImGui::PushStyleColor(ImGuiCol_Text, look().tone(Tone::Bad));
                        ImGui::TextUnformatted("GD's Ignore Damage was on for some of these windows: they won't be legit.");
                        ImGui::PopStyleColor();
                    }
                    ImGui::PopTextWrapPos();
                    if (kit::Button("Cancel", Tone::Bad))
                        GucciEngine::get()->cancelAnalysis();
                }
                ImGui::End();
                return;
            }
            // The same for a level's difficulty being measured (visual/meter.hpp),
            // and how it ended.
            if (auto const news = visual::Meter::get().takeNews(); !news.empty())
                showNotice(news, visual::Meter::get().stopped() ? NotificationIcon::Warning : NotificationIcon::Success, 5.f);
            if (auto& meter = visual::Meter::get(); meter.playing() && PlayLayer::get()) {
                ImGui::SetNextWindowPos(calculateBoxPos(), ImGuiCond_Always);
                ImGui::SetNextWindowBgAlpha(overLevelAlpha(0.7f));
                ImGuiWindowFlags const flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                               ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                               ImGuiWindowFlags_NoNav;
                if (ImGui::Begin("##calculateBox", nullptr, flags)) {
                    UseFont f(Font::Small);
                    float const done = std::clamp(PlayLayer::get()->getCurrentPercent() / 100.f, 0.f, 1.f);
                    ImGui::ProgressBar(done, ImVec2(260.f * look().roomScale(), 0.f),
                                       fmt::format("Total difficulty {:.0f}%", done * 100.f).c_str());
                    ImGui::TextDisabled("Looking at the level");
                    if (kit::Button("Cancel", Tone::Bad))
                        meter.stop("Stopped.");
                }
                ImGui::End();
                return;
            }
            if (auto* pf = Pathfinder::get(); pf->active && PlayLayer::get()) {
                drawClassicSearch(pf);
                return;
            }
            auto const s = absense::status();
            if (!s.running || !PlayLayer::get())
                return;
            ImGui::SetNextWindowPos(ImVec2(10.f, 10.f), ImGuiCond_Always);
            ImGui::SetNextWindowBgAlpha(overLevelAlpha(0.6f));
            ImGuiWindowFlags const flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                           ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
                                           ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
            if (ImGui::Begin("##pathfinderOverlay", nullptr, flags)) {
                UseFont f(Font::Small);
                BoxWrap const wrap;
                ImGui::Text("Pathfinder: %s  |  now %.1f%%  best %.1f%%", s.phase, s.progress * 100.f, s.bestProgress * 100.f);
                // GucciBot (2026-11-15): Show the search's line while the game
                // waits for a decision, and its colour for the drawing.
                auto const& accent = look().pal.accent;
                absense::setSearchAccent(accent.x, accent.y, accent.z);
                if (auto const line = absense::searchLine(); !line.empty())
                    ImGui::TextUnformatted(line.c_str());
            }
            ImGui::End();
        }

        // Switched off (core/bot_switch.hpp): the whole menu is the one switch
        // that turns GucciBot back on.
        void drawSwitchedOff() {
            auto const& io = ImGui::GetIO();
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Appearing,
                                    ImVec2(0.5f, 0.5f));
            // Past 1.40x Text size it grows with the text, as far as the screen.
            float const width = std::max(360.f, std::min(360.f * look().roomScale(), io.DisplaySize.x - 2.f * kMenuMargin));
            ImGui::SetNextWindowSize(ImVec2(width, 0.f), ImGuiCond_Always);
            bool open = true;  // closed through setOpen, as the main window is
            if (ImGui::Begin(fmt::format("{}###switchedoff", brandName()).c_str(), &open,
                             ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize)) {
                kit::BeginCard(brandName(), "Switched off: out of the game until you switch it back on.");
                bool on = botswitch::wanted();
                if (kit::SwitchRow(brandName(), "On puts everything back, no restart needed", &on))
                    botswitch::request(on);
                if (auto const* why = botswitch::waitingFor())
                    kit::Hint(branded(why).c_str());
                kit::EndCard();
            }
            ImGui::End();
            if (!open)
                setOpen(false);
        }

        // The first time the menu opens after the opening video has played, its
        // switch is all there is (Nigel, 2026-12-25: "the switch should be like
        // the first thing you see, and what you do with it is the default").
        // Done opens the menu; from then on the switch is in Settings.
        void drawOpeningVideoQuestion() {
            auto const& io = ImGui::GetIO();
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Appearing,
                                    ImVec2(0.5f, 0.5f));
            float const width = std::max(450.f, std::min(450.f * look().roomScale(), io.DisplaySize.x - 2.f * kMenuMargin));
            ImGui::SetNextWindowSize(ImVec2(width, 0.f), ImGuiCond_Always);
            bool open = true;  // closed through setOpen, as the main window is
            if (ImGui::Begin(fmt::format("{}###openingvideo", brandName()).c_str(), &open,
                             ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize)) {
                kit::BeginCard("Opening video", "It plays when the game opens. Leave this on to see it every time, or "
                                                "switch it off.");
                openingVideoSwitch();
                kit::Hint("You can change it later in Settings.");
                if (kit::Button("Done", Tone::Accent))
                    openingvideo::answered();
                kit::EndCard();
            }
            ImGui::End();
            if (!open)
                setOpen(false);
        }

        // GucciBot (2026-12-29): a card that goes through the menu's pages, the
        // first time the menu opens on a new install (startNoteOnceClear) and
        // from Settings > Look. It turns the pages itself.
        void drawTour() {
            struct Step {
                char const* page;
                char const* text;
            };
            static constexpr Step kSteps[] = {
                {"Macro", "Here you record and play. Set the mode to Record and beat the level: dying and practice "
                          "mode are fine, only what lived stays. Save it, set the mode to Play, and it plays itself."},
                {"Hacks", "Speed, noclip, hitboxes and the rest. While a cheat is on, safe mode keeps your runs from "
                          "counting, so nothing reaches your profile or a leaderboard."},
                {"Calculate", "How many frames you have for each click of a macro, so you see which ones are hard."},
                {"Pathfinder", "It looks for a way through the level you're in, and hands you the macro."},
                {"Render", "Makes a video of a macro."},
                {"Themes", "Pick a look, or make your own."},
                {"Settings", "Hotkeys, and the menu itself. Can't find something? Type it into the search."},
            };
            constexpr int kCount = static_cast<int>(std::size(kSteps));
            static int s_at = -1;  // -1: not up
            static bool s_waiting = Mod::get()->getSavedValue<bool>("tour_waiting", false);
            auto const turnTo = [](int step, int way) {
                // Past a page that's out of the sidebar (disguised).
                while (step >= 0 && step < kCount && !setPageByTitle(kSteps[step].page))
                    step += way;
                if (step >= 0)
                    s_at = step < kCount ? step : -1;
            };
            if (!tourFits())
                return;
            if (s_at < 0) {
                if (!s_waiting && !g_tourAsked)
                    return;
                g_tourAsked = false;
                turnTo(0, 1);
                if (s_at < 0)
                    return;
            }
            auto const& io = ImGui::GetIO();
            float const width = std::max(460.f, std::min(460.f * look().roomScale(), io.DisplaySize.x - 2.f * kMenuMargin));
            // Right under the menu, or over its foot when there's no room.
            static float s_tall = 0.f;
            float const foot = g_menuFoot.y + 10.f;
            bool const fits = foot + s_tall + kMenuMargin <= io.DisplaySize.y;
            ImGui::SetNextWindowPos(ImVec2(g_menuFoot.x, fits ? foot : io.DisplaySize.y - kMenuMargin),
                                    ImGuiCond_Always, ImVec2(0.5f, fits ? 0.f : 1.f));
            ImGui::SetNextWindowSize(ImVec2(width, 0.f), ImGuiCond_Always);
            bool open = true;
            bool const drawn = ImGui::Begin(fmt::format("Quick tour, {} of {}###tour", s_at + 1, kCount).c_str(), &open,
                                            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize);
            s_tall = ImGui::GetWindowSize().y;
            if (drawn) {
                kit::BeginCard(kSteps[s_at].page, branded(kSteps[s_at].text).c_str());
                if (s_at == 0)
                    textSizeRow();
                ImGui::BeginDisabled(s_at == 0);
                if (kit::Button("Back"))
                    turnTo(s_at - 1, -1);
                ImGui::EndDisabled();
                ImGui::SameLine();
                bool const last = s_at + 1 == kCount;
                if (kit::Button(last ? "Done" : "Next", Tone::Accent))
                    turnTo(s_at + 1, 1);
                if (!last && s_at >= 0) {
                    ImGui::SameLine();
                    if (kit::Button("Skip"))
                        open = false;
                }
                kit::EndCard();
            }
            ImGui::End();
            if (!open)
                s_at = -1;
            if (s_at < 0) {
                s_waiting = false;
                Mod::get()->setSavedValue("tour_waiting", false);
                setPageByTitle("Macro");
            }
        }

        // Juice's song (audio/juice_song.hpp) as the frame ends, on every way
        // out of frame(): it stops the first frame the Credits page isn't drawn.
        struct SongFrameEnd {
            ~SongFrameEnd() {
                juicesong::frameEnd();
            }
        };

        // GucciBot (2026-12-25, Nigel's ask): the game's sound is off while a
        // pathfinder runs, the search or the AI. Its restarts and changing speed
        // chopped the song into noise.
        void quietWhilePathfinding() {
            static bool s_quiet = false;
            // Only while a run has the game: an AI run that's over can go on
            // training for minutes, in the menu too. And never in a render, which
            // would have no sound: a start pressed meanwhile waits for its end.
            bool const run = absense::isRunning() || absense::startPending() || Pathfinder::get()->active ||
                             gucci::ai::job::holdsGame();
            bool const quiet = run && PlayLayer::get() && !SLRenderer::get()->isRecording();
            if (quiet == s_quiet)
                return;
            s_quiet = quiet;
            if (quiet)
                GameAudioMute::acquire();
            else
                GameAudioMute::release();
        }

        void frame() {
            // No Assistant Access tool runs inside the menu's frame: Calculate's
            // tick below steps and resets the level (mcp::Server::Hold).
            gucci::mcp::Server::Hold mcpHold;
            gucci::mcp::Server::Busy mcpBusy;  // (mcp_server.hpp)
            // Assistant Access's menu probe (ui/probe.hpp): a frame a tool asked
            // for is captured from here to every return below. Nothing otherwise.
            probe::FrameGuard probeFrame;
            SongFrameEnd songFrameEnd;
            // A press asked for by Assistant Access (ui/press.hpp) moves on a
            // step, before anything is drawn.
            press::step();
            // The menu's search box: a box let go of by Escape or a pick
            // empties, and a highlight that's had its time ends.
            search::frameBegin();
            // The master switch's once-a-frame step: here the game's update for
            // the frame is over, so its code and hooks can come out or go back.
            botswitch::service();
            // What the player's Discord profile says, once they've turned that on.
            discord::service();
            // The frame stepper's buttons over the level (phones).
            stepbuttons::service();
            // The mouse cursor shows while the menu is open, and goes back to
            // what GD wants when it closes (ui/cursor.hpp; Windows only).
            cursor::frame(g_open);
            bool const menuClosed = std::exchange(g_menuClosed, false);
            // A text box lets go of the keyboard after a click on the game, or
            // when the menu closes (ui/touch.cpp).
            touch::letGoOfKeyboard(menuClosed);
            // Settings to disk a moment after they change, and as the menu closes.
            writeSavedValues(menuClosed);
#if defined(GEODE_IS_MOBILE)
            // Before any window is drawn, so a scroll lands this frame.
            touch::frame();
#endif
            quietWhilePathfinding();
#if defined(GEODE_IS_DESKTOP)
            rightclick::frame();
#endif
            if (botswitch::takenOut()) {
                g_brrrHeld = false;  // brrrFollowsTheme: switched off, nothing held
                look().refresh();
                sceneLook();
                if (g_open)
                    drawSwitchedOff();
                return;
            }

            // anticroom's analyzer is driven from here, outside the game's
            // update (it pauses and single-steps the updater itself). Its
            // results are saved the moment a run finishes.
            {
                static bool s_wasRunning = false;
                auto& analyzer = ::Bot::get()->frameWindow();
                bool const running = analyzer.running();
                if (s_wasRunning && !running && analyzer.middleEnded()) {
                    saveMiddlePath();
                    GucciEngine::get()->unmuteAnalysisMusic();
                } else if (s_wasRunning && !running) {
                    auto* gbe = GucciEngine::get();
                    // GucciBot (2026-10-23): a run that was canceled or failed
                    // no longer deletes or replaces the windows saved before it.
                    // GucciBot (2026-11-15): a range or Continue run stopped by
                    // Cancel or by leaving the level saves too: its results hold
                    // every window from before it (lastRunKeptOthers).
                    // GucciBot (2026-11-15, later): a whole run stopped short too: what it
                    // counted, with the older windows of the inputs it hadn't reached, which
                    // Continue counts again (recountFrom).
                    bool const keptOthers = !analyzer.lastRunOk() && analyzer.lastRunKeptOthers();
                    std::string const kept =
                        gbe->saveAcResultsAfterRun(analyzer.lastRunOk() || analyzer.lastRunKeptOthers())
                            ? " The windows saved before this run are kept."
                        : keptOthers && analyzer.recountFrom() != UINT32_MAX
                            ? " What it counted is kept, with the older windows past where it stopped. Continue "
                              "from where it stopped counts those again."
                        : keptOthers ? " What it counted is kept, with every window from before it."
                                     : "";
                    // The run's own last word stays on the Calculate page; the
                    // start message ("Analyzing N inputs.") used to.
                    if (!analyzer.status().empty()) {
                        gbe->fwAcReport = analyzer.status() + kept;
                        gbe->fwAcOk = analyzer.lastRunOk();
                        // Said where you are too: the in-level box goes away when
                        // the run ends, and the Calculate page may be shut (Nigel,
                        // 2026-10-21: "i dont see a finish message"). In lines
                        // that fit the screen (showNotice).
                        // GucciBot (2026-11-18): whole. It was cut at 140 letters,
                        // which ended the time cap's notice at "...where it sto..."
                        // (test pass S7); showNotice wraps it to the screen's width.
                        // (2026-11-18 review) A long one (the capture-death one is
                        // about 500 letters, 10 lines on a small screen) stops at the
                        // end of a sentence instead: the whole of it stays on the
                        // Calculate page.
                        std::string text = analyzer.status();
                        if (text.size() > 300) {
                            size_t const cut = text.rfind(". ", 280);
                            text = cut != std::string::npos && cut > 60
                                       ? text.substr(0, cut + 1) + " The rest is on the Calculate page."
                                       : text.substr(0, 277) + "...";
                        }
                        showNotice("Calculate: " + text + kept,
                                   analyzer.lastRunOk() ? NotificationIcon::Success : NotificationIcon::Warning, 6.f);
                    }
                    // This let go of the removed "Mute while it runs" switch's
                    // mute. Kept (2026-11-10) so the Pathfinder's mute, the
                    // other user of this pair, is let go exactly as it was
                    // with the switch at its default (off).
                    gbe->unmuteAnalysisMusic();
                    // The middle path was asked for, and the macro had to be
                    // counted first (GucciEngine::findMiddlePath).
                    // A macro that dies on the way has one up to there.
                    if (std::exchange(gbe->middleNext, false) && !analyzer.lastRunStopped() &&
                        !analyzer.results().empty())
                        gbe->findMiddlePath(true);
                }
                s_wasRunning = running;
                analyzer.tick(PlayLayer::get());
                // GucciBot (2026-11-15): the windows file, about every two minutes of a run.
                GucciEngine::get()->keepRunningWindows();
                if (auto* pl = PlayLayer::get()) {
                    analyzer.updateProgressOverlay(pl);
                    analyzer.updateLegTrail(pl);
                }
            }

            detail::captureFrameBegin();
            look().refresh();
            sceneLook();
            brrrFollowsTheme();
            // The JMF sky's pictures stay loaded while JupiterBot wears them,
            // and otherwise go once the JMF page has been left a while.
            pages::jupiterArtIdle(themes::active().scene == themes::Scene::Jupiter);
            // SolarBot's stay while it's the theme.
            pages::solarArtIdle(themes::active().scene == themes::Scene::Solar);
            // Every frame, menu open or not: it starts and stops Video Mode's
            // decoder as well as drawing it (trainers/videomode.hpp).
            videomode::drawOverlay();
            // A finished render says so once, with where it went
            // (SLRenderer::publishRenderResult fills the record; nothing read
            // it). Never while the scene is changing: a render that leaves the
            // level when done would take the popup with it.
            if (auto* slr = SLRenderer::get(); slr->m_lastRender.pending && !slr->m_shouldQuit) {
                auto* scene = CCDirector::sharedDirector()->getRunningScene();
                if (scene && !typeinfo_cast<CCTransitionScene*>(scene)) {
                    slr->m_lastRender.pending = false;
                    auto const r = slr->m_lastRender;
                    // The path is UTF-8, and so is the name shown: a std::string
                    // path is the ANSI code page on Windows, which put the
                    // wrong folder behind Open folder for a non-ASCII name
                    // (and path.string() throws for one it can't spell).
                    std::filesystem::path const file(std::u8string(r.path.begin(), r.path.end()));
                    // GucciBot (2026-12-22): a file whose end couldn't be
                    // written (a full disk) said "Render finished" too.
                    std::string const body =
                        r.success ? fmt::format("Saved <cy>{}</c>\n{}x{} at {} fps, {:.1f} s, {:.1f} MB",
                                                gucci::pathToString(file.filename()), r.width, r.height,
                                                r.fps, r.duration, (double)r.fileSize / 1048576.0)
                                  : fmt::format("The end of <cy>{}</c> couldn't be written, so it may not play. "
                                                "Is the disk full?",
                                                gucci::pathToString(file.filename()));
                    Loader::get()->queueInMainThread([body, ok = r.success, dir = file.parent_path()] {
                        createQuickPopup(ok ? "Render finished" : "Render failed", body, "OK", "Open folder",
                                         [dir](auto, bool open) {
                            if (open)
                                geode::utils::file::openFolder(dir);
                        });
                    });
                }
            }
            // Click Indicators' rhythm lane and verdict, menu open or not.
            clickind::drawOverlay();
            // A click pack's background noise, on while clicks would play.
            clicks::tickNoise();
            // Switched off but still in a level: what it was doing has stopped
            // (the analyzer above still walks back), and it leaves the game when
            // the level closes. Until then the menu is the switch.
            if (!botswitch::wanted()) {
                if (g_open)
                    drawSwitchedOff();
                return;
            }
            drawOverlay();
            drawSwitchPress();
            // The trainer lane over the trainer's level, menu open or not.
            pages::trainerLaneOverlay();
            // Video Mode: the click bar over the video instead of the menu,
            // open or closed (the overlay has the way out), and the Video Mode
            // card's settings, folded, over the top of it (the page that
            // holds the card isn't shown). JMF's or the Trainer's; only one
            // is ever on.
            if (GucciEngine::get()->jupiterVideoModeEnabled) {
                pages::jupiterVideoOverlay();
                pages::videoModeSettings(true);
                return;
            }
            if (GucciEngine::get()->trainerVideoModeEnabled) {
                pages::trainerVideoOverlay();
                pages::videoModeSettings(false);
                return;
            }
            if (!g_open)
                return;
            MenuSeeThrough const seeThrough;  // Settings > Look > Menu opacity
            if (openingvideo::asking()) {
                drawOpeningVideoQuestion();
                return;
            }
            if (g_compact) {
                drawCompact();
            } else {
                // Before drawMain reads the page (its look, its title).
                leaveHiddenPage();
                if (layout::windows())
                    drawWindows();
                else
                    drawMain();
                drawTour();
            }
            drawSearchIndex();
        }

    } // namespace

    bool compactTabKey(int keyCode, bool down, bool repeat, bool otherMods, bool typing) {
        static keychord::Taken s_taken;
        int const hotkeys[] = {g_keys.onCompactNext, g_keys.onCompactPrev};
        auto const got = s_taken.on(hotkeys, keyCode, down, repeat, shiftHeld(), otherMods,
                                    !typing && compactListens());
        if (got.pressed >= 0)
            stepCompactTab(got.pressed == 0 ? 1 : -1);
        return got.mine;
    }

    std::string savedMacroTag(std::string const& ext) {
        return macroTag(ext);
    }

    void suspendAssistantAccess() {
        auto* server = mcp::Server::get();
        if (!server->running())
            return;
        g_assistantSuspended = true;
        server->stop();  // the saved choice stays: it's back after a restart too
    }

    void resumeAssistantAccess() {
        if (!g_assistantSuspended)
            return;
        g_assistantSuspended = false;
        auto* server = mcp::Server::get();
        if (server->tools().empty())
            mcp::registerTools(*server);
        if (!server->running() && !server->start(assistantPort()))
            g_assistantAccessFailed = true;
    }

    // ------------------------------------------------- gucci_menu (Assistant Access)

    namespace {
        // A page the sidebar lists: not one the theme hides (Page::hidden, the
        // GBot disguise's). A template so it reads that field only where Page
        // has it.
        template <class P>
        bool pageShown(const P& page) {
            if constexpr (requires { page.hidden; })
                return !(page.hidden && page.hidden());
            else
                return true;
        }

        bool sameName(std::string_view a, std::string_view b, bool exact) {
            if (exact)
                return a == b;
            return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                       return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
                   });
        }

        // The theme a name puts on (setTestTheme): its id, and a custom
        // theme's name. Built-ins first, as a macro's theme tag picks them;
        // the exact name first, then ignoring case.
        struct NamedTheme {
            int id;
            std::string custom;
        };
        std::optional<NamedTheme> namedTheme(const std::string& name) {
            for (bool const exact : {true, false}) {
                for (auto const& t : themes::builtins())
                    if (sameName(t.name, name, exact))
                        return NamedTheme{t.id, {}};
                for (auto const& t : themes::customs())
                    if (sameName(t.name, name, exact))
                        return NamedTheme{kCustomThemeId, t.name};
            }
            return std::nullopt;
        }

        // Out of the sidebar once a test's `theme` is on (pageTitlesWith).
        // The only pages a theme hides are the disguise's (Themes, the JMF
        // Trainer and Credits), so those ask whether the theme then is GBot.
        bool hiddenWith(const Page& page, const std::string* theme) {
            if (!page.hidden)
                return false;
            if (!theme || page.hidden != disguised)
                return page.hidden();
            if (theme->empty())  // the user's own, as applySavedTheme reads it
                return Mod::get()->getSavedValue<int64_t>("active_theme") == themes::kGBotTheme;
            auto const t = namedTheme(*theme);
            return t && t->id == themes::kGBotTheme;
        }
    } // namespace

    namespace pages {
        std::string macroFileLabel(std::string const& name, std::string const& ext) {
            std::string const tag = macroTag(ext);
            return tag.empty() ? name : fmt::format("{} ({})", name, tag);
        }

        float sidebarWidth() {
            return kSidebarWidth * look().roomScale();
        }
    } // namespace pages

    bool hasTheme(const std::string& name) {
        return namedTheme(name).has_value();
    }

    std::vector<std::string> pageTitlesWith(const std::string* theme) {
        std::vector<std::string> out;
        for (auto const& page : kPages)
            if (!hiddenWith(page, theme))
                out.emplace_back(page.title);
        return out;
    }

    bool listsPage(const std::string& title, const std::string* theme) {
        auto const titles = pageTitlesWith(theme);
        for (bool const exact : {true, false})
            for (auto const& t : titles)
                if (sameName(t, title, exact))
                    return true;
        return false;
    }

    std::vector<std::string> pageTitles() {
        std::vector<std::string> out;
        for (auto const& page : kPages)
            if (pageShown(page))
                out.emplace_back(page.title);
        return out;
    }

    std::string pageTitle() {
        return kPages[g_page].title;
    }

    bool setPageByTitle(const std::string& title) {
        for (bool const exact : {true, false})
            for (int i = 0; i < kPageCount; ++i)
                if (pageShown(kPages[i]) && sameName(kPages[i].title, title, exact)) {
                    g_page = i;
                    return true;
                }
        return false;
    }

    bool setTestTheme(const std::string& name) {
        if (name.empty()) {
            bool const theme = g_test.theme;
            bool const effects = g_test.effects;
            g_test = {};
            if (theme)
                applySavedTheme();
            if (effects)
                look().effects = Mod::get()->getSavedValue<bool>("ui_effects", true);
            return true;
        }
        auto const t = namedTheme(name);
        if (!t)
            return false;
        if (t->id == kCustomThemeId)
            themes::setActiveCustom(t->custom);
        else
            themes::setActive(t->id);
        g_test.theme = true;
        g_test.themeId = t->id;
        g_test.themeCustom = t->custom;
        return true;
    }

    void setTestEffects(bool on) {
        g_test.effects = true;
        g_test.effectsOn = on;
        look().effects = on;
    }

    bool endTestTheme() {
        return std::exchange(g_test.theme, false);
    }

    bool moveMenu(float x, float y) {
#if defined(GEODE_IS_MOBILE)
        (void)x;
        (void)y;
        return false;
#else
        if (layout::windows())
            return false;
        g_menuMoveTo = ImVec2(x, y);
        return true;
#endif
    }

    MenuState menuState() {
        lapseTestLook();
        // A test theme that hides the page showing (GBot hides Themes, the
        // JMF Trainer and Credits) moves it at the next frame; said now as
        // where it will be.
        leaveHiddenPage();
        MenuState s;
        s.open = g_open;
        s.compact = g_compact;
        s.compactTab = compactTabName();
        s.page = pageTitle();
        s.pages = pageTitles();
        s.themeId = themes::activeId();
        s.themeName = themes::active().name;
        s.testTheme = g_test.theme;
        for (auto const& t : themes::builtins())
            s.themes.push_back(t.name);
        for (auto const& t : themes::customs())
            s.themes.push_back(t.name);
        s.effects = look().effects;
        s.testEffects = g_test.effects;
        return s;
    }

    StatusLine statusLine() {
        auto const now = doing();
        StatusLine s;
        s.state = now.what;
        switch (now.tone) {
            case Tone::Bad: s.tone = "bad"; break;
            case Tone::Accent: s.tone = "accent"; break;
            case Tone::Good: s.tone = "good"; break;
            default: s.tone = "muted"; break;
        }
        s.safe = safemode::forced();
        s.text = statusNumbers();
        return s;
    }

    std::vector<ListedMacro> listedMacros() {
        auto* gb = GucciEngine::get();
        std::vector<ListedMacro> out;
        out.reserve(gb->storedMacroFiles.size());
        auto const loadedExt =
            gb->replayName.empty() ? std::string() : gucci::pathToString(gb->replay.getCurrentPath().extension());
        for (auto const& [name, ext] : gb->storedMacroFiles) {
            ListedMacro m;
            m.name = name;
            m.ext = ext;
            m.tag = macroTag(m.ext);
            m.selected = name == gb->replayName && ext == loadedExt;
            out.push_back(std::move(m));
        }
        return out;
    }

    std::vector<ForeignMacro> foreignMacroList() {
        std::vector<ForeignMacro> out;
        for (auto const& n : GucciEngine::get()->foreignMacros) {
            ForeignMacro m;
            m.file = n;
            // Named as the card names it (foreignMacrosSection).
            auto const* format = convert::detect(readAll(replaysDir() / pathFromUtf8(n)), n);
            m.known = format != nullptr;
            m.format = format ? formatLabel(*format) : branded("not a format GucciBot knows");
            out.push_back(std::move(m));
        }
        return out;
    }

} // namespace gucci::ui

$on_mod(Loaded) {
    ImGuiCocos::get()
        .setup([] {
            ImGui::GetIO().IniFilename = nullptr;
            // Dear ImGui's own "Programmer error" box over two controls with
            // one ID: for us, in a test launch, never for a player.
            ImGui::GetIO().ConfigDebugHighlightIdConflicts = gucci::safemode::testLaunch();
            gucci::ui::look().loadFonts(gucci::ui::savedTextScale());
            gucci::ui::themes::loadCustoms();
            gucci::ui::loadSettings();
            // The macro list was first read at launch (GucciEngine::initialize),
            // before the custom themes above were known, so macros saved with a
            // custom theme's extension were missing from it until a Refresh.
            gucci::GucciEngine::get()->reloadMacroList();
            if (Mod::get()->getSavedValue<bool>("assistant_access", false)) {
                // Switched off (core/bot_switch.hpp): it starts when GucciBot does.
                // An MCP-only test launch (core/mcp_only.hpp) keeps it on
                // whatever the switch says: it is the one thing that launch is for.
                if (gucci::botswitch::wanted() || gucci::mcponly::launch())
                    gucci::ui::setAssistantAccess(true);
                else
                    gucci::ui::g_assistantSuspended = true;
            }
        })
        .draw([] {
            gucci::ui::frame();
            // The menu's blend, set again before imgui-cocos draws (Denis, 2026-11-29:
            // every glyph of the menu's font drew as a solid box). imgui-cocos sets it
            // once, before this callback (gd-imgui-cocos src/backend.cpp, drawFrame).
            // frame() runs Calculate's tick, which runs the game's scheduler, Geode's
            // main-thread queue and every mod's scheduled code, and a cocos draw in there
            // can leave cocos's premultiplied blend (GL_ONE, GL_ONE_MINUS_SRC_ALPHA).
            // ccGLBlendFunc keeps cocos's state cache in step; the raw calls make sure GL
            // itself has it. Never ccGLInvalidateStateCache here: it calls kmGLFreeAll,
            // which frees the matrix stacks.
            cocos2d::ccGLBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        });
}
