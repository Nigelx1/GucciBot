#pragma once

// What GucciBot can do on the platform it was built for.
//
// GucciBot's engine is a port of Silicate, which is Windows-only: its tick
// loop, TPS bypass and per-tick bookkeeping run on SafetyHook midhooks and byte
// patches placed at fixed addresses in the Windows build of GD, and a few
// subsystems call Windows APIs directly (the renderer loading FFmpeg). Those
// parts are compiled out on macOS, iOS and Android or have a fallback there
// (Assistant Access uses BSD sockets), and off Windows the engine ticks through
// GJBaseGameLayer::processCommands instead of midhooks (GBPortableTick,
// engine_updater.cpp).
//
// GucciBot (2026-12-21): sub-tick clicks aren't one of those parts, though this
// comment used to list "sub-tick CBF recording's raw input". Recording them
// reads the time stamp GD keeps with each press (replay/scbf_input.cpp), which
// Geode hands it with every touch on Android too. Calculate's Sub-tick (CBF)
// counting reads no input at all: it splits the tick in PlayerObject::update
// (hooks/hook_playerobject.cpp). In a GB_FORCE_PORTABLE build both worked: it
// placed touches that carried such a stamp inside their tick, and counted the
// same nine windows as the Windows engine. At 60 pictures a second most clicks
// still land on the tick's edge, on Windows too: LiveRecorder::place looks at
// most two ticks ahead. Neither has been checked on a phone yet.
//
// GB_NATIVE_ENGINE: the Windows engine (midhooks, patches, raw addresses).
// GB_DESKTOP_GL: desktop OpenGL (pixel buffers for the renderer and Video Mode),
//   not OpenGL ES.

#include <Geode/platform/cplatform.h>

#include <Geode/Geode.hpp>

#include <cstdint>

#include <utility>

#include "geode_compat.hpp"

// GB_FORCE_PORTABLE (a TEST-ONLY CMake option, default off; never set by CI,
// build_win.bat or a release) builds Windows with the off-Windows engine, so a
// hidden Windows test game can run the code macOS and Android run.
//
// The Windows engine's midhooks, patches and raw addresses are GD 2.2081's.
// The GD 2.2091 build (Geode 6) runs the off-Windows engine on Windows until
// they are found again in 2.2091 (docs/PORT_2209_ASSESSMENT.md, section 2).
#if defined(GEODE_IS_WINDOWS) && !defined(GB_FORCE_PORTABLE) && !GB_GEODE6
#define GB_NATIVE_ENGINE 1
#else
#define GB_NATIVE_ENGINE 0
#endif

// GB_GD2091_SITES: the GD 2.2091 build (Geode 6, Windows) places the raw
// sites it has 2.2091 addresses for (core/gd_addresses.hpp: the byte patches,
// the shake and teleport midhooks), each checked byte for byte before it goes
// in. The tick loop stays the off-Windows one there (GB_NATIVE_ENGINE 0).
#if defined(GEODE_IS_WINDOWS) && !defined(GB_FORCE_PORTABLE) && GB_GEODE6
#define GB_GD2091_SITES 1
#else
#define GB_GD2091_SITES 0
#endif

// GB_RAW_SITES: this build places midhooks or byte patches at all (the
// machinery in hooks/util_midhook.hpp, the master switch's half of it).
#if GB_NATIVE_ENGINE || GB_GD2091_SITES
#define GB_RAW_SITES 1
#else
#define GB_RAW_SITES 0
#endif

// GB_WORLD_LAYOUTS: GD's Windows memory layout and code addresses, which the
// World (absense/world: the trigger model) and the pathfinder's physics copies
// read raw. Windows only, on both GDs since 2026-12-22 (GB_WORLD_TABLE below
// says whose); on macOS, iOS and Android the World stays off.
#if defined(GEODE_IS_WINDOWS)
#define GB_WORLD_LAYOUTS 1
#else
#define GB_WORLD_LAYOUTS 0
#endif

// GB_WORLD_RUNS: this build can run the World at all (Windows, either GD, but
// not the GB_FORCE_PORTABLE test build). What the menu asks before it says
// that moving objects are followed here; World::init still checks the game
// itself before it turns on.
#if GB_WORLD_LAYOUTS && !defined(GB_FORCE_PORTABLE)
#define GB_WORLD_RUNS 1
#else
#define GB_WORLD_RUNS 0
#endif

// GB_WORLD_TABLE: which GD's Windows layout the World's tables hold in this
// build: the constants in absense/world/offsets.hpp and the code sites
// world/selftest.cpp and world/tierd.cpp check (World::init). 2081 in the
// GD 2.2081 build; 2091 in the GD 2.2091 build (Windows, Geode 6), whose
// values were found in the 2.2091 executable and its bindings (GucciBot,
// lane world2209, 2026-11-23); 0 off Windows. The 2.2091 table is checked
// against Geode 6's bindings when it compiles and against the running game's
// code before the World turns on (World::init), as 2.2081's is.
#if defined(GEODE_IS_WINDOWS) && GB_GEODE6
#define GB_WORLD_TABLE 2091
#elif defined(GEODE_IS_WINDOWS)
#define GB_WORLD_TABLE 2081
#else
#define GB_WORLD_TABLE 0
#endif

// The tables only put the World's reads and writes in the right places. Where
// GD 2.2091's own code differs from the 2.2081 code the World copies, the copy
// follows it behind GB_GEODE6: an array of parents per group (world/def.cpp),
// updateTimers' step in double and the time warp divided out, spawnGroup's
// spawn-abuse exit and the Progress trigger (id 3663; all world/fire.cpp).

// GB_HERE: how the menu names where it is running when a feature works
// differently from Windows on GD 2.2081: "GD 2.2091" in the 2.2091 build
// (Windows, Geode 6), "this platform" on macOS, iOS and Android, on either
// GD. It joins string literals ("Untested on " GB_HERE "."), so the 2.2081
// build's texts stay byte for byte what they were.
#if GB_GEODE6 && defined(GEODE_IS_WINDOWS)
#define GB_HERE "GD 2.2091"
#else
#define GB_HERE "this platform"
#endif

#if defined(GEODE_IS_DESKTOP)
#define GB_DESKTOP_GL 1
#else
#define GB_DESKTOP_GL 0
#endif

// GB_FFMPEG: the renderer and Video Mode have FFmpeg to load (render/ffmpeg.hpp):
// the Windows DLLs and, since 2.0, the macOS dylibs. Not on phones yet.
#if defined(GEODE_IS_WINDOWS) || defined(GEODE_IS_MACOS)
#define GB_FFMPEG 1
#else
#define GB_FFMPEG 0
#endif

// GB_IMGUI_FROM_DRAWSCENE: gd-imgui-cocos draws its frame (GucciBot's menu, the
// in-level boxes and Calculate's tick, all in gucci::ui::frame) from a
// CCDirector::drawScene hook, after the original, on macOS and Android; from
// CCEGLView::swapBuffers on Windows and iOS (gd-imgui-cocos src/hooks.cpp). A
// drawScene hook that returns without calling through has to draw it itself.
#if !defined(GEODE_IS_WINDOWS) && !defined(GEODE_IS_IOS)
#define GB_IMGUI_FROM_DRAWSCENE 1
#else
#define GB_IMGUI_FROM_DRAWSCENE 0
#endif

// GB_GD_CHECKPOINT_POLL: practice checkpoints GD places with its own code,
// past GucciBot's checkpoint hooks, as on an iPhone (the Geode iOS app, iOS
// 27), where until 2.0.1 every death restarted the recording at frame 0.
// GucciBot looks at GD's own checkpoint list between two updates and saves a
// checkpoint it hasn't got under the frame it is at. With Lock delta on, GD
// runs one tick an update, so that is the end of the very tick GD placed it
// in: the level, the player and the frame all come back from the same moment,
// as with GucciBot's own checkpoints. One GD placed for a dead player is taken
// back out of GD's list. (2.0.2; 2.0.1's stopgap saved at the end of the
// drawn frame, up to a few ticks late, and could save a dead player.) Where
// GD runs several ticks in one update (240 TPS with Lock delta off,
// Calculate's batches) it is taken at the start of the next tick instead, a
// tick ahead on GD's clock. hooks/gd_checkpoints.hpp has the details and what
// it doesn't cover; the code is in hooks/hook_playlayer.cpp,
// core/engine_updater.cpp (GucciUpdater::runUpdates, GBPortableTick) and
// hooks/hook_gjbasegamelayer.cpp (gdUpdateSteps). Where the hooks see every
// checkpoint GD's list stays empty, and each look is a count and a compare.
// Off Windows only (on Windows the hooks see every checkpoint, in both files),
// plus GB_FORCE_PORTABLE test builds. TO TURN IT OFF: set this to 0 (the
// test-only bypass checks left in the hooks are constexpr false outside
// GB_FORCE_PORTABLE).
#if !GB_NATIVE_ENGINE && (!defined(GEODE_IS_WINDOWS) || defined(GB_FORCE_PORTABLE))
#define GB_GD_CHECKPOINT_POLL 1
#else
#define GB_GD_CHECKPOINT_POLL 0
#endif

// Geode's gnustl (GD's standard library on Android) has no move assignment for
// gd::map, so a struct holding one, or a GJGameState, must not get an implicit
// move assignment there: declaring the copy assignment makes moves copy. Other
// platforms keep their cheap moves.
#if defined(GEODE_IS_ANDROID)
#define GB_GD_MAP_COPY_ONLY(T) T& operator=(T const&) = default;
#else
#define GB_GD_MAP_COPY_ONLY(T)
#endif

namespace gucci {

    // `dst = std::move(src)` for GD types holding gd::maps (a GJGameState):
    // a copy on Android, where Geode's gnustl has no map move assignment.
    // Copies a gd container into a std::vector element by element: on Android
    // (Geode's gnustl) gd iterators aren't standard iterators, so a std::vector
    // can't be built or assigned from a pair of them.
    template <class Vec, class Container>
    void fillFrom(Vec& out, Container const& in) {
        out.clear();
        out.reserve(in.size());
        for (auto const& e : in) {
            if constexpr (requires { e.first; e.second; })
                out.emplace_back(e.first, e.second);
            else
                out.push_back(e);
        }
    }

    template <class T>
    void gdAssign(T& dst, T& src) {
#if defined(GEODE_IS_ANDROID)
        dst = src;
#else
        dst = std::move(src);
#endif
    }

} // namespace gucci

namespace gucci {

    // GD's fast-rand state (GameToolbox::fast_srand / getfast_srand), which
    // updateRandomSeedOnReset rewinds on every reset and RNG lock pins; the
    // per-checkpoint RNG is captured and restored through these too.
    //
    // Windows: the global itself, at its known address (what GD's inline
    // fast_srand/getfast_srand touch there). Elsewhere GD's own functions,
    // bound on every other platform: on macOS and Android both are real
    // functions, on iOS getfast_srand is Geode's inline read of the global and
    // fast_srand a real function. GD's fast_rand is getfast_srand() * 214013 +
    // 2531011 fed back through fast_srand, so the two are one 64-bit state.
    inline uint64_t readGdRandom() {
#if GB_NATIVE_ENGINE
        return *reinterpret_cast<uint64_t*>(geode::base::get() + 0x6c2e90);
#else
        return GameToolbox::getfast_srand();
#endif
    }

    inline void writeGdRandom(uint64_t state) {
#if GB_NATIVE_ENGINE
        *reinterpret_cast<uint64_t*>(geode::base::get() + 0x6c2e90) = state;
#else
        GameToolbox::fast_srand(state);
#endif
    }

} // namespace gucci
