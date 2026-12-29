#pragma once

// GucciBot (2026-12-29): the Pathfinder page's "Click like a person", for both
// engines. Off by default; each run reads it once, at its start.

#include "tools/click_rules.hpp"

#include <Geode/loader/Mod.hpp>

namespace gucci::clicks {

    inline constexpr char const* kSwitch = "pf_by_hand";
    inline constexpr char const* kPerSecond = "pf_by_hand_clicks";
    inline constexpr char const* kShortest = "pf_by_hand_ms";

    struct Saved {
        bool on = false;
        int perSecond = 10;
        int shortestMs = 25;
    };

    inline Saved saved() {
        auto* const mod = geode::Mod::get();
        return {mod->getSavedValue<bool>(kSwitch, false),
                std::clamp(mod->getSavedValue<int>(kPerSecond, 10), 3, 20),
                std::clamp(mod->getSavedValue<int>(kShortest, 25), 5, 60)};
    }

    inline Rules savedRules(double tps) {
        Saved const s = saved();
        return s.on ? Rules(s.perSecond, (double)s.shortestMs, tps) : Rules();
    }

} // namespace gucci::clicks
