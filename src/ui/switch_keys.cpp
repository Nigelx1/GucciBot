#include "switch_keys.hpp"

#include "kit.hpp"
#include "look.hpp"
#include "search.hpp"
#include "state.hpp"
#include "ui.hpp"
#include "hacks/legit.hpp"

#include <Geode/Geode.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <deque>
#include <utility>
#include <vector>

using namespace geode::prelude;

namespace gucci::ui::switchkeys {

    namespace {
        constexpr const char* kSaved = "switch_hotkeys";

        bool g_onPage = false, g_inRow = false;
        std::string g_page, g_tab, g_card, g_row;
        std::vector<std::string> g_features;  // the switches it's under in that card
        std::vector<std::pair<std::string, std::string>> g_seen;  // the switches drawn on this page: card, row

        std::list<Bound> g_all;
        std::deque<Bound> g_wanted;
        bool g_pressing = false, g_found = false;

        // The switch being drawn; counts it.
        Bound here() {
            std::string card = g_tab.empty() ? g_card : g_tab + ", " + g_card;
            for (auto const& f : g_features)
                if (f != "On")  // the card's own switch: its name says nothing
                    card += ", " + f;
            std::pair<std::string, std::string> const name{card, g_row};
            int const nth = static_cast<int>(std::ranges::count(g_seen, name));
            g_seen.push_back(name);
            return {g_page, name.first, name.second, nth, 0};
        }
        bool same(Bound const& a, Bound const& b) {
            return a.row == b.row && a.card == b.card && a.page == b.page && a.nth == b.nth;
        }
        Bound* find(Bound const& at) {
            for (auto& b : g_all)
                if (same(b, at))
                    return &b;
            return nullptr;
        }
        // From the ImGui frame, so it waits for the game's own.
        void say(std::string text) {
            Loader::get()->queueInMainThread([text = std::move(text)] {
                Notification::create(text, NotificationIcon::Info, 1.5f)->show();
            });
        }
        Bound g_here;  // what pressedByKey counted, for rightClick
    } // namespace

    void page(const char* title) {
        g_onPage = title && *title;
        g_page = g_onPage ? title : "";
        g_tab.clear();
        g_card.clear();
        g_features.clear();
        g_inRow = false;
        g_seen.clear();
    }
    void tab(const char* label) {
        g_tab = label ? label : "";
    }
    void card(const char* title) {
        if (g_onPage)
            g_card = title ? title : "";
    }
    void feature(const char* label) {
        g_features.emplace_back(label ? label : "");
    }
    void featureEnd() {
        if (!g_features.empty())
            g_features.pop_back();
    }
    void row(const char* label) {
        g_inRow = g_onPage && label && *label;
        if (g_inRow)
            g_row = label;
    }

    bool pressedByKey(bool on) {
        if (!g_inRow)
            return false;
        g_here = here();
        if (!g_pressing || g_found || g_wanted.empty() || !same(g_wanted.front(), g_here))
            return false;
        g_found = true;
        if ((ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0) {
            legit::blockKey();
            return false;
        }
        say(branded(g_here.row + (on ? ": on" : ": off")));
        return true;
    }

    void rightClick() {
#if !defined(GEODE_IS_MOBILE)
        if (!g_inRow || search::indexing())
            return;
        static constexpr char kId[] = "##switchkey";
        int* key = fixedKey(g_card, g_here.row);
        if (!key)
            if (auto* b = find(g_here))
                key = &b->key;
        ImGui::OpenPopupOnItemClick(kId, ImGuiPopupFlags_MouseButtonRight);
        if (!ImGui::IsPopupOpen(kId)) {
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_NoSharedDelay)) {
                if (key && *key)
                    kit::Tooltip("Hotkey: %s (right-click to change it)", keyName(*key).c_str());
                else
                    kit::Tooltip("Right-click for a hotkey");
            }
            return;
        }
        if (!key) {
            g_all.push_back(g_here);
            key = &g_all.back().key;
        }
        ImGui::SetNextWindowSize(ImVec2(230.f * std::max(1.f, look().roomScale()), 0.f), ImGuiCond_Always);
        if (!ImGui::BeginPopup(kId))
            return;
        {
            UseFont f(Font::Strong);
            ImGui::TextWrapped("%s", g_here.row.c_str());
        }
        kit::Hint("Its hotkey: click, then press a key, or hold two or three together.");
        if (kit::Key("##key", key))
            saveSettings();
        ImGui::EndPopup();
#endif
    }

    void press(std::function<bool(int hotkey)> const& isHotkey) {
        for (auto const& b : g_all)
            if (b.key != 0 && g_wanted.size() < 8 && isHotkey(b.key))
                g_wanted.push_back(b);
    }

    bool anyCompletes(int key, keychord::Held const& held) {
        return std::ranges::any_of(g_all, [&](Bound const& b) { return keychord::completes(b.key, key, held); });
    }

    std::string const* wantedPage() {
        if (g_wanted.empty())
            return nullptr;
        g_pressing = true;
        g_found = false;
        return &g_wanted.front().page;
    }

    void done() {
        if (!g_found)
            say(branded(g_wanted.front().row + " isn't in the menu right now"));
        g_wanted.pop_front();
        g_pressing = false;
    }

    std::list<Bound>& all() {
        return g_all;
    }

    void load() {
        g_all.clear();
        auto const saved = Mod::get()->getSavedValue<matjson::Value>(kSaved);
        if (!saved.isArray())
            return;
        for (auto const& v : saved) {
            Bound b{v["page"].asString().unwrapOr(""), v["card"].asString().unwrapOr(""),
                    v["row"].asString().unwrapOr(""), static_cast<int>(v["nth"].asInt().unwrapOr(0)),
                    static_cast<int>(v["key"].asInt().unwrapOr(0))};
            if (b.key > 0 && !b.page.empty() && !b.row.empty() && !find(b))
                g_all.push_back(std::move(b));
        }
    }

    void save() {
        auto out = matjson::Value::array();
        for (auto const& b : g_all) {
            if (b.key == 0)
                continue;
            auto v = matjson::Value::object();
            v["page"] = b.page;
            v["card"] = b.card;
            v["row"] = b.row;
            v["nth"] = b.nth;
            v["key"] = b.key;
            out.push(v);
        }
        Mod::get()->setSavedValue<matjson::Value>(kSaved, out);
    }

} // namespace gucci::ui::switchkeys
