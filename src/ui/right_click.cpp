// Right clicks for the menu.
//
// gd-imgui-cocos gives ImGui the left mouse button only: it reads cocos's
// touches, and GD makes touches of the left button alone. So a right click
// never reached the menu: "Right-click unbinds" did nothing, nor did the menu
// on a saved macro's row or the frame editor's right click (DenisGMD and the
// true one, 2026-12-25). Assistant Access presses straight in ImGui
// (ui/press.cpp), so our own tests never saw it.

#include <Geode/Geode.hpp>

#if defined(GEODE_IS_DESKTOP)

#include "ui/right_click.hpp"

#include <Geode/utils/Keyboard.hpp>
#include <imgui-cocos.hpp>

using namespace geode::prelude;

namespace {
    bool g_down = false;  // ImGui has the button down
}

namespace gucci::ui::rightclick {

    void frame() {
#if defined(GEODE_IS_WINDOWS)
        // Geode hears the mouse only while the game is in front: a button held,
        // then let go of after Alt+Tab, never says so. ImGui would keep the mouse
        // to itself, and no left click would reach the game.
        if (g_down && !(GetAsyncKeyState(VK_RBUTTON) & 0x8000)) {
            g_down = false;
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, false);
        }
#endif
    }

} // namespace gucci::ui::rightclick

$execute {
    MouseInputEvent().listen([](MouseInputData& d) {
        if (d.button != MouseInputData::Button::Right || !ImGui::GetCurrentContext())
            return ListenerResult::Propagate;
        bool const press = d.action == MouseInputData::Action::Press;
        ImGuiIO& io = ImGui::GetIO();
        // Over the menu it's the menu's, like the left button; its release
        // follows wherever it lands, so none is left held.
        if (press ? !io.WantCaptureMouse : !g_down)
            return ListenerResult::Propagate;
        g_down = press;
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, press);
        return ListenerResult::Stop;
    }).leak();
}

#endif
