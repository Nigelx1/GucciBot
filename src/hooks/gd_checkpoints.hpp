#pragma once

// GucciBot (2026-11-24, 2.0.1; exact since 2.0.2): practice checkpoints GD
// placed with its own code, off Windows (the code is in hook_playlayer.cpp).
// All of it is behind one switch, GB_GD_CHECKPOINT_POLL in core/platform.hpp.
//
// On an iPhone (the Geode iOS app, iOS 27) a checkpoint placed by hand never
// reached GucciBot's checkpoint hooks (UILayer::onCheck,
// PlayLayer::queueCheckpoint, PlayLayer::processCheckpoints, then the frozen
// tick's markCheckpoint and storeCheckpoint): GD kept it in its own list
// (m_checkpointArray), which GucciBot's storeCheckpoint never fills. At the
// next death GucciBot found no checkpoint of its own and took the respawn for
// a restart (frame 0, the recording started over), while GD put the player
// back at its checkpoint. The finished macro held only the last stretch,
// saved as if it started at 0%. The player's HUD showed it: Frame 182 at the
// checkpoint, 0 after the death.
//
// So GucciBot looks at GD's own list between two updates, which is where it
// saves its own checkpoints too (the frozen tick), and saves one it hasn't
// got there, under the frame it is at. GD places a checkpoint at the very end
// of a tick, inside its update (read from the 2.2081 Windows binary:
// GJBaseGameLayer::update calls processCheckpoints last in each tick). With
// Lock delta on, which GucciBot always runs in Accuracy mode, every update GD
// runs holds exactly one tick, so right after that update is the end of the
// very tick GD made the checkpoint in: the level GD's checkpoint holds and the
// player, game state and random state GucciBot saves are from the same
// moment, under that tick's frame. GucciUpdater::runUpdates looks before the
// first update of each drawn frame (for one GD placed between two updates,
// from a press it took itself) and after every update, and the reset hook
// looks once more before a reset. With Lock delta off at a rate other than
// 240, gdUpdateSteps (hooks/hook_gjbasegamelayer.cpp) runs several updates of
// one tick each inside one of those, and it looks after each of them too.
//
// Not inside the update: there GD has moved the player's node but not yet
// its m_position, which it copies over after the update's ticks (the same
// binary: update sets the node from m_position before the ticks and
// m_position from the node after them). GucciBot's saved player comes back
// from m_position, so a save inside the update put the player back a tick
// early (in 2.0.1's hidden test the first tick after a respawn didn't move
// the player). At 240 TPS with Lock delta off, and in Calculate's batches at
// 240, GD runs several ticks in one update; then the checkpoint is taken at
// the start of the next tick, with the player's node position, as the next
// best moment (GBPortableTick, core/engine_updater.cpp), and that is logged
// once. That moment is not exact: the next tick's first steps have run by
// then (GD's clock, m_totalTime, has gained the tick, and its spawn triggers,
// time mods and time warp have run), so after a respawn there GD's clock runs
// a tick ahead of the one its own checkpoint holds. No hidden test has run it.
//
// A checkpoint GD placed while a player was dead (GD only checks player 1)
// is taken back out of GD's list as well, as GucciBot's own markCheckpoint
// refuses one for a dead player: so GD and GucciBot agree where a respawn goes.
//
// It stays in GD's list, as GD put it there: one GD takes out again itself
// (its own delete, removing them all, practice mode off, its list passing 50)
// comes off GucciBot's list too, and GucciBot's own delete takes one out of
// GD's. A respawn then goes through the normal checkpoint branch. Nothing is
// looked at while the level closes (from beforeQuit to the next level's
// init): GD keeps the layer, its list and practice mode through the quit's
// fade and goes on updating it. Windows is unchanged, in both files.
//
// Two of GD's own ways store a checkpoint later than it was made (2.1; before,
// a respawn there put GucciBot's later player and frame over GD's older
// level): GD's delayed auto checkpoint in the ship, UFO, wave and swing
// (PlayerObject::tryPlaceCheckpoint makes it into m_pendingCheckpoint and
// stores it about 250 ticks later, 50 in quick mode), and a platformer
// checkpoint GD stored in normal mode before practice mode went on. Each look
// keeps GucciBot's half of those the moment GD makes them (keepEarly), and
// they're saved with that when they become practice checkpoints. GucciBot's
// replacement of tryPlaceCheckpoint never makes a delayed one, and whether the
// iPhone runs GD's own is not known. GD drops a delayed one itself (a respawn,
// a gamemode change, one placed by hand), so removePendingCheckpoint does run
// GD's code here.

#include "core/platform.hpp"

class PlayLayer;
class CheckpointObject;

namespace gucci::gdcheckpoints {

#if GB_GD_CHECKPOINT_POLL
    // Between two updates (GucciUpdater::runUpdates, the reset hook): saves a
    // checkpoint GD placed with its own code since the last look.
    void sync(PlayLayer* pl);
    // At the start of a tick, before GD's processCommands (GBPortableTick):
    // the net for an update that ran more ticks after the one GD placed it in.
    void syncInTick(PlayLayer* pl);
    // GucciBot's removeCheckpoint took this one off its own list: off GD's
    // too, if it came from there.
    void forget(PlayLayer* pl, CheckpointObject* cp);
    // A level starting or closing: the last level's are gone with it.
    void clear();
#endif

    // Asks for a practice checkpoint at the next tick, as GD's checkpoint key
    // does (PlayLayer::queueCheckpoint).
    void request(PlayLayer* pl);

#if defined(GB_FORCE_PORTABLE)
    // TEST ONLY, GB_FORCE_PORTABLE builds (never shipped): GucciBot's
    // checkpoint hooks step aside so GD does the job with its own code, as its
    // iOS build seems to. 1: the hooks that place one (UILayer::onCheck,
    // PlayerObject::tryPlaceCheckpoint,
    // processCheckpoints' catch, markCheckpoint, storeCheckpoint; on Windows
    // GD's processCheckpoints calls markCheckpoint as a real function, so the
    // last two have to step aside too). 2: also the ones that take them away
    // (removeCheckpoint, removeAllCheckpoints). Assistant Access's test key
    // test_gd_checkpoints.
    extern int g_bypass;
    inline bool bypassPlacing() {
        return g_bypass >= 1;
    }
    inline bool bypassRemoving() {
        return g_bypass >= 2;
    }
#else
    constexpr bool bypassPlacing() {
        return false;
    }
    constexpr bool bypassRemoving() {
        return false;
    }
#endif

} // namespace gucci::gdcheckpoints
