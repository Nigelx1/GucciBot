#pragma once

// Which of a macro's releases Calculate measures
// (FrameWindowAnalyzer::applyOrbAwareSkip). Pure, so tools/run_fwio_tests.cpp
// checks it outside the game.

namespace gucci::releases {

    // The Releases switches of the Calculate page, with their defaults.
    struct Switches {
        bool dash = true;     // Dash orb releases
        bool ship = true;     // Ship and swing releases
        bool all = false;     // All releases
        bool orbSkip = true;  // Orb-aware release skip
    };

    // `mode`: the released player's, as the analyzer writes it (V wave, H
    // ship, W swing, R robot, C cube, B ball, U UFO, S spider). `endsDash`: the
    // release ended a dash orb's dash. `afterOrb`: that player's click before
    // it touched an orb, and not a dash one.
    //
    // GucciBot (2026-12-22, Nigel's call): letting go of a dash orb is a
    // timing the player has to hit in every mode, so none of the rules for the
    // other releases below it, anticroom's, has a say in it. Its own switch
    // off, it goes by them like any release, as it did before.
    constexpr bool measured(char mode, bool endsDash, bool afterOrb, Switches const& on) {
        if (endsDash && on.dash)
            return true;
        if (!on.all && mode != 'V' && mode != 'H' && mode != 'W' && mode != 'R')
            return false;
        if ((mode == 'H' || mode == 'W') && !on.ship)
            return false;
        return !(on.orbSkip && mode == 'R' && afterOrb);
    }

}  // namespace gucci::releases
