#pragma once

// The tick loop on GD 2.2091 (Windows, Geode 6): GucciBot's port of Silicate
// 1.1.2's design (peony and contributors, GPL-3; tag 1.1.2 of
// git.puppy.lgbt/silicate/silicate, src/bot/updater.cpp and
// src/hooks/GJBaseGameLayer.cpp).
//
// GD 2.2081's Windows engine steered GD's update with five midhooks inside
// GJBaseGameLayer::update (engine_updater.cpp). Silicate 1.1.2 replaced them
// for 2.2091 with one byte-checked patch at 0x3408f0 that makes GD take its
// step count for the update from the bot, plus ordinary hooks: update sets
// that count, getModifiedDelta hands GD exactly that many ticks of 1/tps
// seconds, and processCommands carries the per-tick work. GucciBot's
// off-Windows engine already does the per-tick part the same way
// (GBPortableTick, engine_updater.cpp), so on 2.2091 the patch and the count
// are what's added (hooks/hook_gjbasegamelayer.cpp), and one midhook at the
// top of each step for the back-step store, which processCommands would fill
// too late (kStepStart, core/gd_addresses.hpp).
//
// What GD does at that spot, read from the 2.2091 executable (read only):
// steps = max(1, round(delta * 60 / min(timeWarp, 1) * 4)) into edi, then
// every per-step value is the update's total divided by steps, and a step
// count of 0 or less skips the step loop. With the patch in, the rounded
// number is g_stepCount instead, on every update, whether or not the bot is
// driving. So getModifiedDelta sets g_stepCount on every path to match the
// delta it returns: the bot's count with the bot's delta, or GD's own count
// for GD's own delta (the editor's music playback, GucciBot switched off). A
// count of 0 only ever goes with a delta of 0, which GD checks before it
// reaches the count (0x340834), so its divisions by the count never see a 0.
//
// GucciBot (2026-12-22): where GucciBot's patch differs from Silicate's.
// Silicate's loads edi and jumps over the rest, to 0x340921. GucciBot's puts
// the count where roundf leaves it (xmm0) and goes on at 0x340915, GD's last
// three instructions (the max with 1, then edi), because Click Between
// Frames' Physics Bypass patches exactly those (12 bytes there, version
// 1.5.2) to put its own count in edi. With them jumped over, a player who had
// that option on got a whole drawn frame as one physics step while the bot
// was Off. Now Click Between Frames' count is used for as long as its patch
// is in, as on GD 2.2081, and GucciBot switches the option off while it
// records or plays, as it always has (syncInputMods, engine_core.cpp).
//
// Only the GD 2.2091 Windows build has any of this (core/platform.hpp).

#include "core/platform.hpp"

#include <cstdint>

#if GB_GD2091_SITES
namespace gucci::tick2209 {

    // What GD's update reads as its step count while the patch is in
    // (Silicate 1.1.2's BotUpdater::m_physicsStepCount). A 32-bit value: the
    // patch loads it with `cvtsi2ss xmm0, dword ptr [rdi]`.
    inline uint32_t g_stepCount = 1;

    // The bot's count for the update about to run: GB7GJBaseGameLayer::update
    // sets it before GD's update, getModifiedDelta hands it on.
    inline uint32_t g_botSteps = 1;

    // GucciBot (2026-12-22): GD's own second update. When a Time Warp trigger
    // changes the time warp at the end of a tick and the update has ticks
    // left, GD ends its tick loop there (0x341852), puts their time aside for
    // getModifiedDelta, and once the update's drawing is done calls the
    // layer's update again with a time of 0 (0x341e8e). That call has to get
    // the ticks that are left, and only those (GB7GJBaseGameLayer::update).
    //
    // g_updatingLayer: the layer whose GD update GucciBot is inside of right
    // now, which is how that call is told from a new update.
    // g_halfTicksRun: what that update has run so far, in half ticks, because
    // GD's Click Between Steps runs a tick as two halves (counted in
    // GBPortableTick::processCommands, engine_updater.cpp).
    inline void const* g_updatingLayer = nullptr;
    inline uint32_t g_halfTicksRun = 0;

    // The patch's bytes matched GD's at launch and it was registered with
    // the engine's sites (it goes in and out with the Disable bot switch).
    // Any tick rate can run then.
    bool available();
    // The patch is in GD's code right now.
    bool live();

    // GD's own step count for an update of `delta` seconds at this time warp
    // (the raw m_gameState.m_timeWarp GD reads), computed the way GD's code
    // computes it.
    uint32_t gdSteps(double delta, float timeWarp);

    // High TPS precision works right now: both of its rounding midhooks are
    // in (hooks/hook_playerobject.cpp). The menu's switch asks.
    bool highTpsReady();

} // namespace gucci::tick2209
#endif
