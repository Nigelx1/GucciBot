#pragma once

// What visual difficulty shows in the level: the things that have to be seen,
// marked by how well they can be, and a panel with the numbers.

class PlayLayer;

namespace gucci::visual {

    struct Overlay {
        bool outlines = true;  // off: circles
        bool numbers = true;
        bool panel = true;
        // Colors along the progress bar, for a measured level (meter.hpp). On
        // its own: it shows nothing a player can't see.
        bool bar = false;
        static Overlay& get();
        void load();  // the switches, as saved; the counter's too
        void save() const;
        // From the node in the level, right after the counter took its look.
        void draw(PlayLayer* pl);
        // How much of the screen's height the panel takes up right now, from
        // the bottom: Calculate's readout in that corner goes on top of it.
        float panelShare() const;
        // Its shader. A new one is made when it's needed: full screen switched
        // on or off, or a phone's screen gone, takes the old one with it.
        void release();
    };

} // namespace gucci::visual
