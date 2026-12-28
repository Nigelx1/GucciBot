#pragma once

// Where visual difficulty hangs in a level: a node drawn right after the level
// and before GD's interface.

#include <string>

namespace gucci::visual {

    // Tests only (test_settings "visual_dump"): the next `count` looks, one
    // every `every` ticks, as files in <GucciBot's folder>/visual_dump.
    void dumpLooks(int count, int every);
    std::string dumpState();

} // namespace gucci::visual
