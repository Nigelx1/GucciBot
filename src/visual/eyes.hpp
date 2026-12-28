#pragma once

// GucciBot's look at the level for visual difficulty: the frame GD has just
// drawn, shrunk, and beside it the same view with only the things a player has
// to see, each in a color of its own (shot.hpp). Runs inside the level's own
// drawing (visual/node.cpp), so it sees the level and none of what comes after:
// not GD's interface, not GucciBot's overlays.

#include "visual/shot.hpp"

#include <functional>
#include <vector>

class GameObject;
class PlayLayer;
class PlayerObject;

namespace gucci::visual::eyes {

    // How tall the small picture is; as wide as the game's own shape makes it.
    constexpr int kHeight = 360;
    constexpr int kMaxWidth = 960;

    // Takes a look and waits for the GPU to hand it over. False when there is
    // nothing to see or the GPU won't make the textures.
    bool look(PlayLayer* pl, Shot& out);

    // One thing now on screen: its box, 0 to 1 from the top left.
    struct OnScreen {
        int32_t uid = 0;
        Kind kind = Kind::None;
        float x0 = 0.f, y0 = 0.f, x1 = 0.f, y1 = 0.f;
    };
    // The color a thing is marked in (0xAABBGGRR, ImGui's order; 0: not at all).
    using ColorFor = std::function<uint32_t(int32_t uid, Kind kind)>;

    // Draws an outline around what's on screen, `wide` pixels, into whatever GD
    // is drawing to; 0 or less draws nothing and only fills `seen`.
    bool outlines(PlayLayer* pl, ColorFor const& color, float wide, std::vector<OnScreen>& seen);

    // Which side of a solid the player has run into (scores.hpp, Side), or
    // Hit::kWhole: a slope, a spike, anything that isn't a box.
    int sideHit(GameObject* object, PlayerObject* player);

    // Lets the textures go: the level closed, or the GPU's context is gone.
    void release();

} // namespace gucci::visual::eyes
