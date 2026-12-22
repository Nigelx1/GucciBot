// Layout mode (Hacks > Visual): an object shows even if the level's creator hid
// it (Nigel, 2026-11-23): a hidden spike still kills. Ported from Silicate's
// GameObject::addGlow hook (Silicate 1.1.0 and 1.1.2 src/hooks/GameObject.cpp,
// by peony, GPL-3). Silicate's clears the Hide flag here and hides the
// decoration too; GucciBot's does both in PlayLayer::addObject
// (hook_playlayer.cpp, 2026-12-21), because GD hasn't settled every object's
// type yet at this point, and because the level needs the flag (below).
//
// Why addGlow: as GD builds a level object from the level string
// (GameObject::objectFromVector) it calls addGlow, and only after that
// saveActiveColors, which turns the Hide flag into m_isInvisible (Hide and not
// in the editor) and the no-fade flag into the one it draws by, and never
// clears them again. GameObject::activateObject returns before
// showing the sprite or its glow when m_isInvisible is set. What GD itself
// never draws (triggers, collision blocks) got m_isInvisible before this, in
// customSetup, so only here can the two still be told apart. Read from the GD
// binaries: objectFromVector is addGlow's only caller (2.2081 Windows 0x19e193,
// then saveActiveColors at 0x19eb8b; 2.2091 0x29b39f).
//
// A creator's Hide stays on the object (GucciBot, 2026-12-22). GD adds a second
// half and guide art to a portal that doesn't have it, and every object takes
// the next unique ID. With Hide cleared, every object after a hidden portal got
// another ID than in the real level, and random triggers pick by it: they
// picked differently, so a macro made in the layout could fail in the level.
//
// It takes the levels opened with Layout mode on (GucciBot.hpp, layoutLevel).

#include "core/GucciBot.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/GameObject.hpp>

#include <utility>

using namespace geode::prelude;
using namespace gucci;

class $modify(GB7LayoutGameObject, GameObject) {
    // gd::string is std::string on Geode 6 (core/geode_compat.hpp, through
    // GucciBot.hpp), so the same line builds both GD versions.
    void addGlow(gd::string frame) {
        GameObject::addGlow(std::move(frame));

        if (!GucciEngine::get()->inLayoutLevel() || !PlayLayer::get())
            return;

        // GD never draws this one, whatever its creator chose. Without the flag,
        // addObject leaves it that way.
        if (m_isInvisible)
            m_isHide = false;
        // No fading at the screen's edges either (Silicate sets this here too).
        // It also sets the no-enter flag. GucciBot (2026-12-22): not here, the
        // level's enter effects stay. They move, turn and scale the sprite, and
        // GD plays by the sprite in places: where a teleport puts you, how far a
        // cube snaps onto the next block (checkSnapJumpToObject), a hitbox that
        // isn't centered on its object. Without the effects a teleport portal
        // was touched 17 ticks later than in the real level.
        m_isDontFade = true;
    }
};
