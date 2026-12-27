#pragma once

// Safe mode's GD 2.2091 half (Geode 6). 2.209 added systems 2.2081
// doesn't have: death tracking and its upload, playtime, platformer saves,
// platformer leaderboard times with an input recording, GD's own speed slider
// and keys, and GD's own Ignore Damage. hacks/safemode_2209.cpp keeps each one
// to Nigel's rules (2026-11-16):
//  1. death data, playtime and platformer leaderboard times (with their input
//     recordings) follow safe mode, the same as a completion;
//  2. GD's speed slider and keys drive GucciBot's speed, the way Silicate 1.1.2
//     does it; GD's own speed is otherwise held at 1x, and any speed but 1x is
//     a cheat;
//  3. GD's Ignore Damage is a cheat (red dot, safe mode, Legit only);
//  4. no platformer save is written for an attempt with the bot or a cheat on
//     in it; legit runs save as normal. A full restart with every cheat off
//     starts a clean attempt that saves again; a respawn at a checkpoint
//     doesn't (Nigel, 2026-11-19; until then the whole visit stayed held).
// None of it is in the GD 2.2081 file: everything here is behind
// GB_SAFETY_2209, which is 0 there.
//
// GucciBot (2026-12-22): macOS and Android too, and iPhone since 2026-12-27.
// The guards are the same on every platform, and they hold where GucciBot knows
// GD's own file: each raw field is used only once GD's code around it was found
// where it should be. Only Windows' file has been read (core/gd_safety_sites.hpp).
// Until they are, what needs such a check stays off there and every run counts
// as a cheat; the log and Settings > Diagnostics say so.

#include "core/geode_compat.hpp"  // GB_GEODE6

#include <Geode/Geode.hpp>

#if GB_GEODE6
#define GB_SAFETY_2209 1
#else
#define GB_SAFETY_2209 0
#endif

// GucciBot (2026-12-27): iPhone and iPad too. Seven of the functions the
// guards hook have no known address in the iPhone's GD 2.2091:
// GJGameLevel::dtBumpRun, dtBumpBucket and saveNewScore,
// PlayLayer::dtBumpCell and dtCommitPlaytime, and GameLevelManager's
// uploadDeathData and writePlatformerSaveJournal. What they guard is kept to
// the rules from the functions around them there; safemode_2209.cpp says how
// at each. GB_TEST_FEWER_GUARDS makes a Windows file that does it the same
// way, so that it can be tested.
#if GB_SAFETY_2209 && (defined(GEODE_IS_IOS) || defined(GB_TEST_FEWER_GUARDS))
#define GB_FEWER_GUARDS 1
#else
#define GB_FEWER_GUARDS 0
#endif

// GucciBot (2026-12-25): GucciBot is new on an iPhone or iPad with GD 2.2091,
// and says so once when the game opens (Nigel). It also said that safe mode
// didn't work there yet, until the guards were in (2026-12-27).
#if GB_GEODE6 && defined(GEODE_IS_IOS)
#define GB_NEW_ON_IPHONE 1
namespace gucci {
    inline constexpr const char* kNewOnIphone =
        "GucciBot on iPhone and iPad with GD 2.2091 is new and not tested on a real iPhone yet. If something looks "
        "wrong, please tell us. Settings > Diagnostics shows whether all of safe mode is in.";
}
#else
#define GB_NEW_ON_IPHONE 0
#endif

#if GB_SAFETY_2209

#include <string>

namespace gucci::safereport {
    struct Report;  // hacks/safety_report.hpp
}

namespace gucci::safemode {

    // safemode.cpp: the run is kept from counting (the Safe mode switch, a
    // test launch's forced safe mode, or auto safe mode with a cheat on in
    // this attempt).
    bool runShielded();

    // The same for the attempt GD's reset is starting, while it runs: a clean
    // one after a cheated one is counted.
    bool attemptShielded();

    // GD's own Ignore Damage is on in this attempt, or GD's own speed isn't
    // 1x (safemode.cpp's cheatingNow reads it).
    bool gdOwnCheat();

    // Legit only (hacks/legit.cpp): GD's Ignore Damage on, and turning it off
    // the way GD's resetLevel does.
    bool gdIgnoreDamageOn();
    void gdIgnoreDamageOff();

    // GD's no-progress flag (kPlSpeedChanged, "Used Speed Change") raised
    // while one of these is alive, and m_isTestMode with it when asked: GD's
    // own death tracker, playtime and progress then skip (Silicate 1.1.2's
    // NoProgress). Without the flag's byte check only m_isTestMode is raised;
    // nothing happens if `on` is false.
    class NoProgress {
    public:
        NoProgress(PlayLayer* pl, bool on, bool testMode = true);
        ~NoProgress();
        NoProgress(NoProgress const&) = delete;
        NoProgress& operator=(NoProgress const&) = delete;

    private:
        PlayLayer* m_pl = nullptr;
        bool m_raisedTest = false;
        bool m_raisedSpeed = false;
        bool m_wasTest = false;
        bool m_wasSpeed = false;
    };

    // Settings > Diagnostics (ui/pages/safety_card.cpp): the byte checks, every
    // guard and whether it's in, this launch's counts, and whether GD's records
    // of the level moved since it started. The way to test the guards where
    // Assistant Access can't: on a phone and on a Mac.
    safereport::Report safetyReport();
    // The block's button was pressed: from now on GD's records of a level may be
    // read for it, on a Mac and a phone too (mayReadRecords, safemode_2209.cpp).
    void watchRecords();
    // They may be read already: always where GD's byte checks passed.
    bool recordsWatched();

    // For Assistant Access's safety2209_probe key (mcp/test_settings.cpp):
    // what each guard let through or held back this launch.
    std::string probeCounts();
    // What GD keeps about the level being played and the player's stats, for a
    // test to compare before and after (the death tracker, playtime, attempts,
    // percent, stars, achievements, GD's own speed and Ignore Damage).
    std::string probeLevel();
    // A test launch's probe actions (the caller checks it is one); returns ""
    // when done, else why not. "upload" calls GD's death-data upload through
    // GucciBot's hook (always held back in a test launch, so nothing leaves the
    // PC); the rest are listed in safemode_2209.cpp.
    std::string probeAction(std::string const& action);

    // Tests only (safety2209_probe "counts_on"): this launch's attempts count
    // as a player's do, but for what would leave the game: nothing is saved,
    // sent or reported. Always false outside a test launch.
    bool testCounts();

}  // namespace gucci::safemode

#endif
