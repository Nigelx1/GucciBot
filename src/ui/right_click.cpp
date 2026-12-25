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

#include <Geode/utils/Keyboard.hpp>
#include <imgui-cocos.hpp>

using namespace geode::prelude;

$execute {
    MouseInputEvent().listen([](MouseInputData& d) {
        static bool s_down = false;
        if (d.button != MouseInputData::Button::Right || !ImGui::GetCurrentContext())
            return ListenerResult::Propagate;
        bool const press = d.action == MouseInputData::Action::Press;
        ImGuiIO& io = ImGui::GetIO();
        // Over the menu it's the menu's, like the left button; its release
        // follows wherever it lands, so none is left held.
        if (press ? !io.WantCaptureMouse : !s_down)
            return ListenerResult::Propagate;
        s_down = press;
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, press);
        return ListenerResult::Stop;
    }).leak();
}

#endif
