#pragma once

// Right clicks for the menu (right_click.cpp).

namespace gucci::ui::rightclick {

    // Once a frame, inside ImGui's: a button that isn't down anymore is let go
    // of. Desktop only.
    void frame();

} // namespace gucci::ui::rightclick
