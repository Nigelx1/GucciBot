#pragma once

// GucciBot (2026-11-29): which file names a band's sound and picture may
// hold. Standard library only, so the offline tests check it
// (tools/run_fwio_tests.cpp).
//
// A band's sound or picture is a file name. A relative one is looked for in
// the mod's config folder (where bands/ is), then in its resources
// (FrameWindowSound::play, framewindow.cpp's bandImageFile); the band
// editor's Sound and Image fields take any path the player types, a drive's
// included. Three rules:
//
// - inModFolders: what a settings text (Paste settings, Import from file) may
//   set. The text can be anyone's, so only a file in the mod's own folders,
//   named the way the mod names them: bands/x.ogg (Choose a sound, Import
//   folder), bands/<pack>/x.ogg (a sound pack), or a file the mod comes with
//   (fw_default.mp3). An import leaves any other name out.
// - sharedName: how a settings text names a band's file. A bell older builds
//   saved as a full path into the save folder's fw_assets goes by its own
//   name there (fw_1.wav), which inModFolders keeps.
// - networkOrDevice: what the mod never opens, whatever saved.json says. On
//   Windows, opening a network path (\\host\share\a.png, //host/share/a.png,
//   \\?\UNC\host\share\a.png) connects to that computer, which learns the
//   player's IP address and can be handed a hash of their Windows password
//   (NTLM); one that doesn't answer stalls the game until Windows gives up.
//   Each marker drawn and each sound played opened the band's file. Found by
//   an independent review of the settings import (2.0.2's draft, 8b185b87).

#include "tools/utf8.hpp"

#include <cstddef>
#include <string>
#include <string_view>

namespace gucci::bandpath {

    inline bool separator(char c) {
        return c == '/' || c == '\\';
    }

    // A Windows network or device path: two separators first, of either kind
    // (\\host\share, //host/share, \/host, \\?\..., \\.\...), or a separator,
    // ?? and a separator (\??\..., which Windows hands on as it is,
    // \??\UNC\host\share included). Those are every root name a Windows path
    // has besides a drive letter (std::filesystem's split on Windows, either
    // slash). Checked on every platform: no real path elsewhere starts so.
    inline bool networkOrDevice(std::string_view path) {
        if (path.size() >= 2 && separator(path[0]) && separator(path[1]))
            return true;
        return path.size() >= 4 && separator(path[0]) && path[1] == '?' && path[2] == '?' && separator(path[3]);
    }

    namespace detail {
        // s is `upper` with any ASCII letters in s in either case.
        inline bool sameUpper(std::string_view s, std::string_view upper) {
            if (s.size() != upper.size())
                return false;
            for (std::size_t i = 0; i < s.size(); ++i) {
                char c = s[i];
                if (c >= 'a' && c <= 'z')
                    c = static_cast<char>(c - 'a' + 'A');
                if (c != upper[i])
                    return false;
            }
            return true;
        }
    } // namespace detail

    // CON, PRN, AUX, NUL, COM0 to COM9, LPT0 to LPT9 (and COM or LPT with a
    // superscript 1, 2 or 3), CONIN$ and CONOUT$, in either case, with or
    // without an extension or spaces before it: Windows opens a device under
    // those names instead of a file (Windows 10 in any folder), and reading
    // one (a console's input, a serial port) can wait without end (not
    // tried). Share files and sound packs refuse most of them already
    // (share_bundle's fileNameOk).
    inline bool deviceName(std::string_view part) {
        auto stem = part.substr(0, part.find('.'));
        while (!stem.empty() && stem.back() == ' ')
            stem.remove_suffix(1);
        for (std::string_view name : {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"})
            if (detail::sameUpper(stem, name))
                return true;
        if (stem.size() < 4 || !(detail::sameUpper(stem.substr(0, 3), "COM") || detail::sameUpper(stem.substr(0, 3), "LPT")))
            return false;
        auto const n = stem.substr(3);
        return (n.size() == 1 && n[0] >= '0' && n[0] <= '9') || n == "\xC2\xB9" || n == "\xC2\xB2" || n == "\xC2\xB3";
    }

    // One folder or file name in a path inModFolders takes: not empty; no
    // ':' (a drive, C: or C:x, and Windows' file:stream and COM1: forms); no
    // control character (a NUL would end the path early where it's opened);
    // not starting or ending with a dot or a space, so never . or .. (or ...)
    // and never a name Windows opens as another one (it drops a dot or a
    // space at the end); not a device (deviceName).
    inline bool plainPart(std::string_view part) {
        if (part.empty() || part.front() == '.' || part.front() == ' ' || part.back() == '.' || part.back() == ' ')
            return false;
        for (char ch : part) {
            unsigned char const c = static_cast<unsigned char>(ch);
            if (c < 0x20 || c == 0x7F || ch == ':')
                return false;
        }
        return !deviceName(part);
    }

    // The longest name inModFolders takes, in bytes. No file in the mod's
    // folders has one nearly as long.
    inline constexpr std::size_t kMaxName = 1024;

    // A file in the mod's own folders, as a settings text may name it: UTF-8,
    // at most kMaxName bytes, relative (no drive and no / or \ first, so no
    // network or device path either), and each name between one / or \ and
    // the next a plainPart. Both slashes count on every platform: a text made
    // on one is read on another.
    inline bool inModFolders(std::string_view path) {
        if (path.empty() || path.size() > kMaxName || !utf8::valid(path))
            return false;
        std::size_t start = 0;
        for (std::size_t i = 0; i <= path.size(); ++i) {
            if (i < path.size() && !separator(path[i]))
                continue;
            if (!plainPart(path.substr(start, i - start)))
                return false;
            start = i + 1;
        }
        return true;
    }

    // The bells the mod comes with (resources/fw_assets/*.wav in mod.json;
    // the offline tests check this list against that folder), one for each
    // row of Default Look's legend (defaultlook::bellFor). Geode puts each
    // one in the mod's resources folder under its name alone, where a
    // relative name is looked for after the config folder.
    inline constexpr std::string_view kBells[] = {"fw_1.wav",   "fw_2.wav",   "fw_3.wav",  "fw_4.wav",
                                                  "fw_5_6.wav", "fw_7_8.wav", "fw_9_12.wav"};

    // A full path on any platform: / or \ first (a Mac's or a phone's, or
    // the top of a Windows drive), or a drive letter, ':' and / or \.
    inline bool fullPath(std::string_view path) {
        if (!path.empty() && separator(path[0]))
            return true;
        if (path.size() < 3 || path[1] != ':' || !separator(path[2]))
            return false;
        char const d = path[0];
        return (d >= 'A' && d <= 'Z') || (d >= 'a' && d <= 'z');
    }

    // How a settings text names a band's sound or picture. Older builds
    // saved each band's bell as a full path into the save folder's fw_assets
    // (C:\Users\<name>\AppData\Local\GeometryDash\geode\mods\nigelx1.guccibot\fw_assets\fw_1.wav),
    // and main.cpp still copies the bells there from the resources for those
    // bands, so a save from then holds such a path in every band. A text
    // names that bell by its own name (fw_1.wav): the file the copy was made
    // from, which every device has in its resources and inModFolders keeps,
    // with no Windows user name in it. Copy settings writes it so, an import
    // reads it so, and an import compares the bands so (fw_settings_store.cpp).
    // Found by an independent review: an import left those paths out, so on
    // such a save Copy settings then Paste settings of unchanged settings
    // emptied every band's sound. A full path (fullPath) whose last two names
    // are exactly fw_assets and a bell, with either slash, becomes the bell's
    // name; any other path comes back as it is, a network or device one
    // included (the mod never opens those, so they're never a bell).
    inline std::string sharedName(std::string_view path) {
        if (fullPath(path) && !networkOrDevice(path)) {
            std::size_t const fileAt = path.find_last_of("/\\");
            std::string_view const file = path.substr(fileAt + 1);
            std::string_view const folders = path.substr(0, fileAt);
            std::size_t const folderAt = folders.find_last_of("/\\");
            if (folderAt != std::string_view::npos && folders.substr(folderAt + 1) == "fw_assets")
                for (std::string_view const bell : kBells)
                    if (file == bell)
                        return std::string(bell);
        }
        return std::string(path);
    }

} // namespace gucci::bandpath
