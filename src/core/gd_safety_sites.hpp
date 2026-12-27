#pragma once

// GucciBot (2026-12-22): safe mode's numbers for GD 2.2091 on macOS, Android
// and iOS (hacks/safemode_2209.cpp). Windows' are in core/gd_addresses.hpp
// (Lane B), under the same names.
//
// Where a field is comes from Geode's bindings here (offsetof), not from a
// number typed in. What the bindings can't give is proof. On Windows each
// field's place was read out of GD's own file, and GucciBot looks for that
// code before it touches the field. GD's Mac and Android files haven't been
// read yet, so every check below is empty: "not known yet". What needs it
// stays off, nothing is written to a place nobody has checked, and every run
// counts as a cheat until the numbers are in (safemode_2209.cpp, checks()).
//
// TO FILL A BLOCK IN, once that platform's GD 2.2091 file is here (the Mac's
// holds both Mac games; it is only read, never run):
//
//     python -I tools/gd_sites.py "<the file, or the .apk it is in>" --look
//
// finds each place by what GD's code does there, says what to look for so it
// can be checked by eye, and prints the block to paste over the empty one
// (--write src/core/gd_safety_sites.hpp does the pasting). That is all there is
// to do: the hooks and everything built on them are in already. If GD's file
// has a field somewhere else than the bindings do, the build stops at a
// static_assert below.

#include "core/gd_addresses.hpp"  // GuardedSite, GuardedCheck

#if GB_GEODE6 && (defined(GEODE_IS_MACOS) || defined(GEODE_IS_ANDROID) || defined(GEODE_IS_IOS))

#include <Geode/binding/GJBaseGameLayer.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/binding/PlayerObject.hpp>

#include <cstddef>
#include <initializer_list>

namespace gucci::gdaddr::v2091 {

    // The offsets GD's own code uses, read from its file; 0 is "not read yet".
    struct FileOffsets {
        uintptr_t plIgnoreDamageUsed = 0;
        uintptr_t plSpeedChanged = 0;
        uintptr_t plSaveCheckpoint = 0;
        uintptr_t gblSpeed = 0;
        uintptr_t gblMusicSpeed = 0;
        uintptr_t gblIgnoreDamage = 0;
        uintptr_t playerIgnoreDamage = 0;
        uintptr_t levelPracticeAttempts = 0;
        uintptr_t gblTestMode = 0;
        uintptr_t gblLevel = 0;
        uintptr_t gblPlayer1 = 0;
        uintptr_t gblPlayer2 = 0;
    };

    // A function this game has no copy of: the compiler put its code inside
    // the one function that calls it, so there is nothing to hook.
    inline constexpr uintptr_t kNoSuchFunction = ~uintptr_t{0};

#if defined(GEODE_IS_INTEL_MAC)
    // ==== imac: the Mac game, Intel. Not read yet.
    inline constexpr FileOffsets kFile{};
    inline constexpr GuardedCheck kCheckFlags{"PlayLayer no-progress flags", {}};
    inline constexpr GuardedCheck kCheckSpeed{"GD speed", {}};
    inline constexpr GuardedCheck kCheckMusicSpeed{"GD music speed", {}};
    inline constexpr GuardedCheck kCheckIgnoreDamageOff{"Ignore Damage fields", {}};
    inline constexpr GuardedCheck kCheckPracticeAttempts{"GJGameLevel practice attempts", {}};
    inline constexpr GuardedCheck kCheckSaveCheckpoint{"PlayLayer platformer save checkpoint", {}};
    inline constexpr GuardedSite kDtBumpCell{0, {}, "PlayLayer::dtBumpCell"};
    inline constexpr GuardedSite kDtBumpBucket{0, {}, "GJGameLevel::dtBumpBucket"};
#elif defined(GEODE_IS_ARM_MAC)
    // ==== m1: the Mac game, Apple silicon. Not read yet.
    inline constexpr FileOffsets kFile{};
    inline constexpr GuardedCheck kCheckFlags{"PlayLayer no-progress flags", {}};
    inline constexpr GuardedCheck kCheckSpeed{"GD speed", {}};
    inline constexpr GuardedCheck kCheckMusicSpeed{"GD music speed", {}};
    inline constexpr GuardedCheck kCheckIgnoreDamageOff{"Ignore Damage fields", {}};
    inline constexpr GuardedCheck kCheckPracticeAttempts{"GJGameLevel practice attempts", {}};
    inline constexpr GuardedCheck kCheckSaveCheckpoint{"PlayLayer platformer save checkpoint", {}};
    inline constexpr GuardedSite kDtBumpCell{0, {}, "PlayLayer::dtBumpCell"};
    inline constexpr GuardedSite kDtBumpBucket{0, {}, "GJGameLevel::dtBumpBucket"};
#elif defined(GEODE_IS_ANDROID64)
    // ==== android64: Android, 64-bit (lib/arm64-v8a/libcocos2dcpp.so). Not read yet.
    inline constexpr FileOffsets kFile{};
    inline constexpr GuardedCheck kCheckFlags{"PlayLayer no-progress flags", {}};
    inline constexpr GuardedCheck kCheckSpeed{"GD speed", {}};
    inline constexpr GuardedCheck kCheckMusicSpeed{"GD music speed", {}};
    inline constexpr GuardedCheck kCheckIgnoreDamageOff{"Ignore Damage fields", {}};
    inline constexpr GuardedCheck kCheckPracticeAttempts{"GJGameLevel practice attempts", {}};
    inline constexpr GuardedCheck kCheckSaveCheckpoint{"PlayLayer platformer save checkpoint", {}};
#elif defined(GEODE_IS_ANDROID32)
    // ==== android32: Android, 32-bit (lib/armeabi-v7a/libcocos2dcpp.so). Not read yet.
    inline constexpr FileOffsets kFile{};
    inline constexpr GuardedCheck kCheckFlags{"PlayLayer no-progress flags", {}};
    inline constexpr GuardedCheck kCheckSpeed{"GD speed", {}};
    inline constexpr GuardedCheck kCheckMusicSpeed{"GD music speed", {}};
    inline constexpr GuardedCheck kCheckIgnoreDamageOff{"Ignore Damage fields", {}};
    inline constexpr GuardedCheck kCheckPracticeAttempts{"GJGameLevel practice attempts", {}};
    inline constexpr GuardedCheck kCheckSaveCheckpoint{"PlayLayer platformer save checkpoint", {}};
#elif defined(GEODE_IS_IOS)
    // ==== ios: the iPhone and iPad game. Not read yet.
    inline constexpr FileOffsets kFile{};
    inline constexpr GuardedCheck kCheckFlags{"PlayLayer no-progress flags", {}};
    inline constexpr GuardedCheck kCheckSpeed{"GD speed", {}};
    inline constexpr GuardedCheck kCheckMusicSpeed{"GD music speed", {}};
    inline constexpr GuardedCheck kCheckIgnoreDamageOff{"Ignore Damage fields", {}};
    inline constexpr GuardedCheck kCheckPracticeAttempts{"GJGameLevel practice attempts", {}};
    inline constexpr GuardedCheck kCheckSaveCheckpoint{"PlayLayer platformer save checkpoint", {}};
#endif

    // ---- The fields, where the bindings have them (gd_addresses.hpp says what
    // GD keeps in each). The bindings' names are their own guesses: a player's
    // Ignore Damage is called m_maybeCanRunIntoBlocks.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
    inline constexpr uintptr_t kPlIgnoreDamageUsed = offsetof(PlayLayer, m_ignoreDamageInAttempt);
    inline constexpr uintptr_t kPlSpeedChanged = offsetof(PlayLayer, m_speedhackInAttempt);
    inline constexpr uintptr_t kPlSaveCheckpoint = offsetof(PlayLayer, m_lastSavedCheckpoint);
    inline constexpr uintptr_t kGblSpeed = offsetof(GJBaseGameLayer, m_speedhack);
    inline constexpr uintptr_t kGblMusicSpeed = offsetof(GJBaseGameLayer, m_speedhackAudio);
    inline constexpr uintptr_t kGblIgnoreDamage = offsetof(GJBaseGameLayer, m_ignoreDamage);
    inline constexpr uintptr_t kPlayerIgnoreDamage = offsetof(PlayerObject, m_maybeCanRunIntoBlocks);
    inline constexpr uintptr_t kLevelPracticeAttempts = offsetof(GJGameLevel, m_practiceAttempts);

    // ---- GD's file and the bindings have to agree. The last four are the
    // members safe mode uses by name, which gd_addresses.hpp's side checks the
    // same way for Windows (safemode_2209.cpp).
    constexpr bool agree(uintptr_t file, uintptr_t bindings) {
        return file == 0 || file == bindings;
    }
#define GB_AGREE(field, bindings, name) \
    static_assert(agree(kFile.field, bindings), name " isn't where GD's own code has it (kFile." #field ")")
    GB_AGREE(plIgnoreDamageUsed, kPlIgnoreDamageUsed, "PlayLayer::m_ignoreDamageInAttempt");
    GB_AGREE(plSpeedChanged, kPlSpeedChanged, "PlayLayer::m_speedhackInAttempt");
    GB_AGREE(plSaveCheckpoint, kPlSaveCheckpoint, "PlayLayer::m_lastSavedCheckpoint");
    GB_AGREE(gblSpeed, kGblSpeed, "GJBaseGameLayer::m_speedhack");
    GB_AGREE(gblMusicSpeed, kGblMusicSpeed, "GJBaseGameLayer::m_speedhackAudio");
    GB_AGREE(gblIgnoreDamage, kGblIgnoreDamage, "GJBaseGameLayer::m_ignoreDamage");
    GB_AGREE(playerIgnoreDamage, kPlayerIgnoreDamage, "PlayerObject::m_maybeCanRunIntoBlocks");
    GB_AGREE(levelPracticeAttempts, kLevelPracticeAttempts, "GJGameLevel::m_practiceAttempts");
    GB_AGREE(gblTestMode, offsetof(GJBaseGameLayer, m_isTestMode), "GJBaseGameLayer::m_isTestMode");
    GB_AGREE(gblLevel, offsetof(GJBaseGameLayer, m_level), "GJBaseGameLayer::m_level");
    GB_AGREE(gblPlayer1, offsetof(GJBaseGameLayer, m_player1), "GJBaseGameLayer::m_player1");
    GB_AGREE(gblPlayer2, offsetof(GJBaseGameLayer, m_player2), "GJBaseGameLayer::m_player2");
#undef GB_AGREE
#pragma clang diagnostic pop

    // A check counts only with the offsets GD's code there uses: the bytes
    // alone don't say the bindings mean the same field.
    constexpr bool withOffsets(GuardedCheck const& check, std::initializer_list<uintptr_t> offsets) {
        if (check.places[0].expect.size() == 0) return true;  // not read yet
        for (uintptr_t offset : offsets) {
            if (offset == 0) return false;
        }
        return true;
    }
    static_assert(withOffsets(kCheckFlags, {kFile.plIgnoreDamageUsed, kFile.plSpeedChanged}), "fill in kFile too");
    static_assert(withOffsets(kCheckSpeed, {kFile.gblSpeed}), "fill in kFile too");
    static_assert(withOffsets(kCheckMusicSpeed, {kFile.gblMusicSpeed}), "fill in kFile too");
    static_assert(withOffsets(kCheckIgnoreDamageOff, {kFile.gblIgnoreDamage, kFile.playerIgnoreDamage,
                                                      kFile.gblPlayer1, kFile.gblPlayer2}), "fill in kFile too");
    static_assert(withOffsets(kCheckPracticeAttempts, {kFile.levelPracticeAttempts, kFile.gblLevel}), "fill in kFile too");
    static_assert(withOffsets(kCheckSaveCheckpoint, {kFile.plSaveCheckpoint}), "fill in kFile too");

} // namespace gucci::gdaddr::v2091

#endif // GB_GEODE6 && (GEODE_IS_MACOS || GEODE_IS_ANDROID || GEODE_IS_IOS)
