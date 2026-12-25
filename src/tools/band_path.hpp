#pragma once

// GucciBot (2026-11-29): which file names a band's sound and picture may
// hold. Standard library only, so the offline tests check it
// (tools/run_fwio_tests.cpp).
//
// A band's sound or picture is a file name. A relative one is looked for in
// the mod's config folder (where bands/ is), then in its resources
// (FrameWindowSound::play, framewindow.cpp's bandImageFile); the band
// editor's Sound and Image fields take any path the player types, a drive's
// included. Seven rules:
//
// - inModFolders: where a name a settings text (Paste settings, Import from
//   file) sets may point. The text can be anyone's, so only into the mod's
//   own folders: a relative name of plain parts. An import leaves any other
//   name out.
// - modsOwnName: how that name must be spelled, the way the mod names a
//   band's file itself: bands/x.ogg (Choose a sound, Import folder),
//   bands/<pack>/x.ogg (a sound pack), or for a sound one of the few the mod
//   comes with that it sets on bands (bandSound: the bells, fw_default.mp3,
//   the clip for each window), byte for byte. So not the mod's songs or its
//   other pictures, and not a file the mod comes with in another case. An
//   import leaves any other name out.
// - ofKind: a sound is an ogg, mp3 or wav and a picture a png or jpg, by its
//   name, as the band editor's pickers take them. An import keeps no other,
//   and the mod never opens another as a band's sound or picture.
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
// - openable: the file itself, before anything reads it: a file, not a
//   folder, of 1 byte to 32 MB (kMaxFileBytes).
// - onDisk: the file a name opens, as the file system spells it, which the
//   caches of sounds and pictures go by, so a file named in another case
//   (BIG_BRRR.MP3 for big_brrr.mp3) is still one file (checked on Windows;
//   on macOS it's realpath's spelling, not checked).

#include "tools/utf8.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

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

    // Render presets are files people share. True when a preset's value for
    // this box could make the PC contact another computer, or name a file the
    // player never picked (2026-12-22):
    //  - a network path, in any box (Folder and the intro card's Font take one);
    //  - in Folder, a colon past the drive letter: FFmpeg reads "http:..." as
    //    an address to send the video to, with slashes after it or without;
    //  - in Extra FFmpeg options, any slash: they go to the video encoder,
    //    whose own options can name files (-stats, -x264-params stats=...),
    //    and FFmpeg's quotes can hide a network path (/'/host') from a check
    //    for two slashes in a row.
    inline bool presetReachesOut(std::string_view key, std::string_view value) {
        if (networkOrDevice(value))
            return true;
        if (key == "render_output_folder") {
            bool const drive = value.size() >= 2 && value[1] == ':' &&
                               ((value[0] >= 'A' && value[0] <= 'Z') || (value[0] >= 'a' && value[0] <= 'z'));
            return value.find(':', drive ? 2 : 0) != std::string_view::npos;
        }
        return key == "render_video_args" && value.find_first_of("/\\") != std::string_view::npos;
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

        // s is `lower` with any ASCII letters in s in either case.
        inline bool sameLower(std::string_view s, std::string_view lower) {
            if (s.size() != lower.size())
                return false;
            for (std::size_t i = 0; i < s.size(); ++i) {
                char c = s[i];
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
                if (c != lower[i])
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

    // A control character (0x00 to 0x1F, 0x7F). No band's name or file has
    // one: a NUL ends a path early where it's opened, so
    // "avformat-62.dll", a NUL and ".png" is a picture by its name (ofKind)
    // and opens the DLL. Refused where the text is read (fwio::bandText;
    // plainPart below for a settings text's file names).
    inline bool hasControl(std::string_view text) {
        for (char const ch : text) {
            unsigned char const c = static_cast<unsigned char>(ch);
            if (c < 0x20 || c == 0x7F)
                return true;
        }
        return false;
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
        if (hasControl(part) || part.find(':') != std::string_view::npos)
            return false;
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

    // What a band's file is for: the sound it plays, or the picture drawn in
    // place of its markers' shape.
    enum class Kind { Sound, Picture };

    // The extensions a band's sound and picture may have, in either case:
    // what the band editor's Choose a sound, Choose a picture and Import
    // folder take (ui/band_files.cpp checks each file against these lists)
    // and what its Sound and Image hints have always said (an ogg, mp3 or
    // wav; a png or jpg). Every name the mod sets on a band has one: the
    // bells (fw_1.wav), fw_default.mp3, the clip for each window (3f SFX.mp3),
    // a sound pack's sounds, a file the pickers brought in.
    inline constexpr std::string_view kSoundExtensions[] = {".ogg", ".mp3", ".wav"};
    inline constexpr std::string_view kPictureExtensions[] = {".png", ".jpg", ".jpeg"};

    // A path's extension, by std::filesystem::path::extension()'s rule (the
    // pickers check that one): the last name's (after the last / or \), from
    // its last dot, or none when that name has no dot but a first one (.png
    // is a name, not an extension) or is . or ..
    inline std::string_view extensionOf(std::string_view path) {
        std::size_t const slash = path.find_last_of("/\\");
        std::string_view const name = slash == std::string_view::npos ? path : path.substr(slash + 1);
        std::size_t const dot = name.rfind('.');
        if (dot == std::string_view::npos || dot == 0 || name == "..")
            return {};
        return name.substr(dot);
    }

    // An extension (.ogg, .PNG) that is one of kind's, in either case.
    inline bool kindExtension(std::string_view ext, Kind kind) {
        auto const oneOf = [ext](auto const& list) {
            for (std::string_view const e : list)
                if (detail::sameLower(ext, e))
                    return true;
            return false;
        };
        return kind == Kind::Sound ? oneOf(kSoundExtensions) : oneOf(kPictureExtensions);
    }

    // A band's sound or picture named as that kind of file, by its name
    // alone: bands/x.ogg and fw_1.wav are sounds, bands/x.PNG a picture;
    // x.png.dll, an ogg as a picture, a png as a sound and a name with no
    // extension are neither. An import keeps no other (fwio::bandFile), and
    // the mod never opens another as a band's sound or picture, whatever
    // saved.json says (FrameWindowSound::play, framewindow.cpp's
    // bandImageFile). Found by an independent review: a settings text could
    // set a band's picture to any file in the mod's folders, its own
    // avcodec-62.dll (106 MB) and jmf_showcase.mp4 (62 MB) included, which
    // cocos read whole, found no picture in, and read again at every marker;
    // or to a sound pack's file, so anyone's bytes reached the picture loader.
    inline bool ofKind(std::string_view path, Kind kind) {
        return kindExtension(extensionOf(path), kind);
    }

    // The biggest file the mod opens as a band's sound or picture: 32 MB, the
    // most Choose a sound, Choose a picture, Import folder and a sound pack
    // bring in as one file (bundle::kMaxEntry; ui/band_files.cpp checks the
    // two stay the same). The band sounds the mod comes with (bandSound) are
    // under 0.5 MB each; its songs are up to 10 MB, and a settings text can't
    // name them (modsOwnName).
    inline constexpr std::uintmax_t kMaxFileBytes = std::uintmax_t{32} << 20;

    // A band's sound or picture file as the file system describes it, before
    // anything reads it: a file (not a folder or a device) of 1 byte to
    // kMaxFileBytes. Asked for its size, not opened. The mod hands no other
    // to FMOD or cocos.
    inline bool openable(std::filesystem::path const& file) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(file, ec))
            return false;
        std::uintmax_t const size = std::filesystem::file_size(file, ec);
        return !ec && size > 0 && size <= kMaxFileBytes;
    }

    // The bells the mod comes with (resources/fw_assets/*.wav in mod.json;
    // the offline tests check this list against that folder), one for each
    // row of Default Look's legend (defaultlook::bellFor). Geode puts each
    // one in the mod's resources folder under its name alone, where a
    // relative name is looked for after the config folder.
    inline constexpr std::string_view kBells[] = {"fw_1.wav",   "fw_2.wav",   "fw_3.wav",  "fw_4.wav",
                                                  "fw_5_6.wav", "fw_7_8.wav", "fw_9_12.wav"};

    // A sound the mod comes with that it sets on a band itself, byte for
    // byte: a bell (kBells: Default Look's, All Bells'), fw_default.mp3 (All
    // Brrr's, Default Look's without bells), or the clip a band with no sound
    // plays for each window (0f SFX.mp3 to 6f SFX.mp3). Each is under 0.5 MB
    // (the offline tests check the files in resources/). The mod's other
    // sounds are for other things: the songs big_brrr*.mp3 and
    // jupiter_music.mp3 (2.5 to 9.8 MB, 2 to 5 minutes long, which play()
    // would decode whole, 24 to 53 MB each, counted from their MP3 frames)
    // and the Credits page's juice_song.ogg.
    inline bool bandSound(std::string_view name) {
        for (std::string_view const bell : kBells)
            if (name == bell)
                return true;
        if (name == "fw_default.mp3")
            return true;
        return name.size() == 10 && name[0] >= '0' && name[0] <= '6' && name.substr(1) == "f SFX.mp3";
    }

    // The mod's own sound a sound pack's band asks for by name (its "bundled"
    // entry), as the band gets it: only one the mod sets on a band itself
    // (bandSound). Any other, one of the songs the player typed in the Sound
    // field by hand say, comes in as no sound of its own, which plays the
    // window's clip, so the rest of the pack still comes in.
    inline std::string packsBundled(std::string_view name) {
        return bandSound(name) ? std::string(name) : std::string();
    }

    // A band sound this long (over 30 seconds, or over 16 MB once decoded:
    // many channels, a high rate) is played from its file as it goes, not
    // decoded whole first (FrameWindowSound::play): the 32 MB an ogg or mp3
    // may be can hold hours, gigabytes decoded. No length FMOD could tell (0)
    // counts as long.
    inline constexpr std::uint64_t kLongSoundMs = 30'000;
    inline constexpr std::uint64_t kLongSoundBytes = std::uint64_t{16} << 20;
    inline bool playsFromFile(std::uint64_t ms, std::uint64_t decodedBytes) {
        return ms == 0 || ms > kLongSoundMs || decodedBytes > kLongSoundBytes;
    }

    // A name in the config folder's bands/, spelled as the mod writes it:
    // bands, then / or \ and the rest (bands/x.ogg, bands/<pack>/x.ogg).
    inline bool inBands(std::string_view path) {
        return path.size() > 6 && path.substr(0, 5) == "bands" && separator(path[5]);
    }

    // A band's file named the way the mod names one itself, as a settings
    // text may name it (fwio::bandFile, with inModFolders and ofKind): in
    // bands/ (Choose a sound, Choose a picture, Import folder, a sound pack),
    // or for a sound one of the mod's own band sounds (bandSound). Found by
    // an independent review: a text could name any file the mod comes with,
    // its songs included, and on Windows and macOS each in another case
    // (BIG_BRRR.MP3), so 256 bands could each make FMOD decode a song again
    // (where a file is opened, onDisk now gives every spelling of one file
    // one key). The mod never sets a picture it comes with on a band, so a
    // picture is in bands/.
    inline bool modsOwnName(std::string_view path, Kind kind) {
        return inBands(path) || (kind == Kind::Sound && bandSound(path));
    }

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

    // The file a band's name opens, as the file system spells it
    // (std::filesystem::canonical: on Windows the name Windows keeps for it,
    // in its own case, with an 8.3 short name made long, as the offline tests
    // check; elsewhere realpath's, which on macOS isn't checked), for the
    // caches FMOD's sounds and cocos's pictures are kept in
    // (FrameWindowSound::play, framewindow.cpp's bandImageFile), which go by
    // the name they're given. Windows and macOS look a name up in either
    // case, so BIG_BRRR.MP3, Big_Brrr.Mp3 and big_brrr.mp3 open one file, and
    // by the name each was read, decoded and kept on its own (found by an
    // independent review). The file as given when the file system can't say,
    // or says it with two separators first (a network or \\?\ form), so this
    // never hands on a path networkOrDevice would refuse.
    inline std::filesystem::path onDisk(std::filesystem::path const& file) {
        std::error_code ec;
        std::filesystem::path real = std::filesystem::canonical(file, ec);
        auto const& n = real.native();
        bool const twoSeparators = n.size() >= 2 && (n[0] == '/' || n[0] == '\\') && (n[1] == '/' || n[1] == '\\');
        if (ec || n.empty() || twoSeparators)
            return file;
        return real;
    }

} // namespace gucci::bandpath
