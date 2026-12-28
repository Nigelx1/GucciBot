#pragma once

// Every number visual difficulty uses, in one place: the scores (scores.cpp)
// and the total (total.cpp) read nothing else. A file visual_model.json in
// GucciBot's save folder replaces any of them by name (model_file.cpp), so
// other weights, or a score left out, need no new build.
//
// The idea of counting a level's visual difficulty this way, thing by thing
// (seen, standing out, in clutter, in the dark, in flashes), is zXdasfsa2's.
// The code and the starting numbers here are GucciBot's own.

#include <string>

namespace gucci::visual {

    struct Model {
        int version = 2;
        std::string name = "GucciBot's own, experimental";

        // Covered: a color step across a thing's outline of `edgeLow` or less
        // can't be seen, one of `edgeHigh` or more can't be missed (CIELAB).
        // Looked for up to `edgeReach` pixels off the outline.
        float edgeLow = 3.f, edgeHigh = 12.f;
        int edgeReach = 3;
        float edgeOffLoss = 0.12f;  // less sure per pixel off

        // Blends in: how far a thing's look is from what's around it
        // (`around` level units), in spreads of that; half at `standsOutHalf`.
        float around = 45.f;
        float standsOutHalf = 1.5f;
        float floorL = 4.f, floorA = 3.f, floorB = 3.f, floorContrast = 2.f;

        float clutterHalf = 22.f;  // Cluttered: spread of the surroundings, half at this
        float darkFull = 60.f;     // Dark: lightness of the brightest tenth, 0 dark at this
        float flashFull = 60.f;    // Flashing: lightness change between looks

        // What they add up to: the chance to see a thing in time.
        float base = -4.5f;
        float visible = 3.f, standsOut = 11.5f, clutter = 1.f, dark = 1.f, flash = 1.f;

        // Which things count: those the player gets to in `soonFrom` to
        // `soonTo` seconds, less the further they are above or below.
        float soonFrom = 0.1f, soonTo = 0.8f;
        float reachUpDown = 95.f;
        float iconWeight = 1.f;

        // Whether what a click is about was seen in time (total.cpp): from
        // `seenFrom` to `seenTo` seconds before it, the best `glance` seconds
        // of that. What's hit more than `about` seconds after the click can
        // still be seen after it. `orbWeight`: how much more an orb says about
        // when to click than what's hit without it.
        float seenFrom = 0.8f, seenTo = 0.15f;
        // A tenth of a second is about how long the eye adds up light: walls
        // that only flash up with the music are seen, too.
        float glance = 0.1f, about = 0.5f;
        float orbWeight = 4.f;

        // The player the total is for (hours, total.cpp). `firstHour`: how
        // precise they are after an hour on the level, one over how many
        // seconds their clicks are off by (standard deviation, 17 ms); it goes
        // up with the hours to the power of `practice` (10.5 ms after ten
        // hours, 6.6 after a hundred). `blind`: how many times that a click
        // made from memory is off. `respawn`: seconds lost to each miss.
        float firstHour = 60.f, practice = 0.2f;
        float blind = 1.5f;
        float respawn = 1.f;

        int smallest = 12;  // pixels; anything smaller isn't scored
    };

    struct ModelNumber {
        char const* name;
        float Model::*at;
    };
    inline constexpr ModelNumber kModelNumbers[] = {
        {"edgeLow", &Model::edgeLow},
        {"edgeHigh", &Model::edgeHigh},
        {"edgeOffLoss", &Model::edgeOffLoss},
        {"around", &Model::around},
        {"standsOutHalf", &Model::standsOutHalf},
        {"floorL", &Model::floorL},
        {"floorA", &Model::floorA},
        {"floorB", &Model::floorB},
        {"floorContrast", &Model::floorContrast},
        {"clutterHalf", &Model::clutterHalf},
        {"darkFull", &Model::darkFull},
        {"flashFull", &Model::flashFull},
        {"base", &Model::base},
        {"visible", &Model::visible},
        {"standsOut", &Model::standsOut},
        {"clutter", &Model::clutter},
        {"dark", &Model::dark},
        {"flash", &Model::flash},
        {"soonFrom", &Model::soonFrom},
        {"soonTo", &Model::soonTo},
        {"reachUpDown", &Model::reachUpDown},
        {"iconWeight", &Model::iconWeight},
        {"seenFrom", &Model::seenFrom},
        {"seenTo", &Model::seenTo},
        {"glance", &Model::glance},
        {"about", &Model::about},
        {"orbWeight", &Model::orbWeight},
        {"firstHour", &Model::firstHour},
        {"practice", &Model::practice},
        {"blind", &Model::blind},
        {"respawn", &Model::respawn},
    };

    // The one in use (in the game: model_file.cpp).
    Model const& model();

} // namespace gucci::visual
