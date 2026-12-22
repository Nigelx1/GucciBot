#pragma once

// GucciBot (2026-12-22): click packs from a .zip, and the folder names a pack
// may use. QEMU Geometry Dash (2026-12-06): a ZCB click pack wouldn't import.
// Packs are shared as .zip files, mostly with the pack inside a folder of its
// own, and only a pack's folder put straight into clickpacks/ was read.
//
// Pure: no Geode, no game, no file system (tools/run_clickzip_tests.cpp tests
// it offline). audio/clicks.cpp writes the files and plays them.
//
// The zip comes from someone else, so none of its names becomes a path: a
// sound goes into a folder this file names (player1/clicks) under its own file
// name with only plain letters, digits and signs left in it. What isn't a
// sound isn't unpacked at all, and the zip reader (share_bundle.hpp) checks
// sizes before anything is.

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gucci::clickzip {

    // A pack's folders, one row a kind of sound: clicks, releases, soft clicks,
    // soft releases (clicks.cpp's Kind). First GucciBot's own name for it, then
    // the one other bots' packs use.
    constexpr std::array<std::array<char const*, 2>, 4> kFolders{{
        {"clicks", "hardClicks"},
        {"releases", "hardReleases"},
        {"softClicks", "microClicks"},
        {"softReleases", "microReleases"},
    }};

    // Folder names compare without case, spaces, _ or -: "Soft Clicks",
    // "soft_clicks" and "softClicks" are one folder.
    std::string plain(std::string_view folder);
    // The folder's row in kFolders, or -1 when it isn't one of them.
    int kindOf(std::string_view folder);

    // A sound file's name (WAV, MP3, OGG, FLAC or AIFF).
    bool isSound(std::string_view fileName);

    // The .zip itself may be this big, and what's unpacked of it.
    constexpr uint64_t kMaxZip = 256ull << 20;
    constexpr uint64_t kMaxSound = 128ull << 20;
    constexpr uint64_t kMaxSounds = 512ull << 20;

    struct Result {
        std::string problem;  // why nothing came of it, to follow "It": "has no sounds in it"
        int sounds = 0;       // how many were handed over
        int leftOut = 0;      // sounds elsewhere in the zip (another pack, a folder no pack has)
    };

    // Hands over the pack in a zip, wherever in it the pack is, sound by sound:
    // `put` gets the sound's place in the pack ("player1/clicks/3.wav",
    // "noise.wav"; plain ASCII, / between folders, no two the same whatever the
    // case) and its bytes, and returns false to stop. A zip with several packs
    // gives the one with the most sounds.
    Result unpack(std::span<uint8_t const> zip,
                  std::function<bool(std::string const& place, std::vector<uint8_t> const& bytes)> const& put);

} // namespace gucci::clickzip
