// Click packs from a .zip (src/tools/clickpack_zip). Run from the repo root (run_tests.bat).
//
// 1. The pack comes out the same however it's packed: at the top of the zip,
//    in a folder of its own, two folders deep, with \ between folders.
// 2. Other bots' layouts: ZCB's player1/hardclicks with a noise track, folder
//    names with other case, spaces, _ or -; loose clicks beside a noise track.
// 3. Left out: a Mac's __MACOSX copies, hidden files, texts and pictures,
//    sounds deeper than a pack keeps them, a second (smaller) pack.
// 4. No name in the zip becomes a path: .. and drive letters, Windows device
//    names, other alphabets, a very long name, two names that end up the same.
// 5. Refused with a reason: no sounds, not a zip, a damaged sound, more files
//    or bytes than allowed, one that says it's huge. A bad file that isn't a
//    sound doesn't spoil the pack. put's false stops it.
//
// run_clickzip_tests --read <file.zip>: lists what comes out of one.

#include "tools/clickpack_zip.hpp"
#include "tools/share_bundle.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace bundle = gucci::bundle;
namespace clickzip = gucci::clickzip;

namespace {

    int g_failed = 0;
    int g_checks = 0;

    void check(bool ok, std::string const& what) {
        ++g_checks;
        if (!ok) {
            std::printf("FAIL: %s\n", what.c_str());
            ++g_failed;
        }
    }

    using Bytes = std::vector<uint8_t>;
    using Files = std::map<std::string, std::string>;

    Bytes zipOf(std::vector<std::string> const& names) {
        std::vector<bundle::Entry> entries;
        for (auto const& n : names) {
            std::string const text = "sound:" + n;  // its bytes say where it was
            entries.push_back({n, n.ends_with('/') ? Bytes{} : Bytes(text.begin(), text.end())});
        }
        std::string error;
        auto z = bundle::writeZip(entries, error);
        check(!z.empty(), "writeZip: " + error);
        return z;
    }

    // Where each entry's name sits in the zip's list of files.
    size_t central(Bytes const& zip, std::string const& name) {
        for (size_t at = zip.size(); at-- > 46;) {
            if (std::memcmp(zip.data() + at - 46, "PK\x01\x02", 4) == 0 && at + name.size() <= zip.size() &&
                std::memcmp(zip.data() + at, name.data(), name.size()) == 0 &&
                (zip[at - 46 + 28] | zip[at - 46 + 29] << 8) == static_cast<int>(name.size()))
                return at - 46;
        }
        return std::string::npos;
    }

    clickzip::Result run(Bytes const& zip, Files& out) {
        out.clear();
        return clickzip::unpack(zip, [&](std::string const& place, Bytes const& bytes) {
            check(!out.contains(place), "given twice: " + place);
            out[place] = std::string(bytes.begin(), bytes.end());
            return true;
        });
    }

    std::string list(Files const& f) {
        std::string s;
        for (auto const& [k, v] : f)
            s += k + " | ";
        return s;
    }

    // The zip's sounds land exactly there: {place, the entry it came from}.
    void gives(std::string const& what, std::vector<std::string> const& names, Files const& want, int leftOut = 0) {
        Files got;
        auto const r = run(zipOf(names), got);
        check(r.problem.empty(), what + ": " + r.problem);
        Files expect;
        for (auto const& [place, entry] : want)
            expect[place] = "sound:" + entry;
        check(got == expect, what + ": got " + list(got));
        check(r.sounds == static_cast<int>(want.size()), what + ": counted " + std::to_string(r.sounds));
        check(r.leftOut == leftOut, what + ": left out " + std::to_string(r.leftOut));
    }

    void refused(std::string const& what, Bytes const& zip, std::string const& says) {
        Files got;
        auto const r = run(zip, got);
        check(r.problem.find(says) != std::string::npos, what + ": says \"" + r.problem + "\"");
    }

    int readFile(char const* path) {
        std::ifstream f(path, std::ios::binary);
        Bytes const zip((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        size_t total = 0;
        auto const r = clickzip::unpack(zip, [&](std::string const& place, Bytes const& bytes) {
            std::printf("%9zu  %s\n", bytes.size(), place.c_str());
            total += bytes.size();
            return true;
        });
        std::printf("%d sounds, %zu bytes, %d left out%s%s\n", r.sounds, total, r.leftOut,
                    r.problem.empty() ? "" : ", it ", r.problem.c_str());
        return r.problem.empty() ? 0 : 1;
    }

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--read")
        return readFile(argv[2]);

    // ---- 1. wherever the pack is
    for (std::string const in : {"", "My Pack/", "packs/My Pack/", "packs\\My Pack\\"}) {
        std::string const s = in.find('\\') != std::string::npos ? "\\" : "/";
        std::vector<std::string> names{in + "clicks" + s + "1.wav", in + "clicks" + s + "2.wav",
                                       in + "releases" + s + "1.wav", in + "softClicks" + s + "a.ogg"};
        if (!in.empty() && s == "/")
            names.insert(names.begin(), in);  // the folder's own entry
        gives("pack in \"" + in + "\"", names,
              {{"clicks/1.wav", in + "clicks" + s + "1.wav"}, {"clicks/2.wav", in + "clicks" + s + "2.wav"},
               {"releases/1.wav", in + "releases" + s + "1.wav"}, {"softClicks/a.ogg", in + "softClicks" + s + "a.ogg"}});
    }

    // ---- 2. other bots' layouts
    gives("ZCB's", {"zcb pack/player1/hardclicks/1.wav", "zcb pack/player1/clicks/1.wav", "zcb pack/player1/softreleases/1.wav",
                    "zcb pack/player1/microreleases/1.wav", "zcb pack/player2/clicks/1.wav", "zcb pack/noise.wav"},
          {{"player1/hardClicks/1.wav", "zcb pack/player1/hardclicks/1.wav"}, {"player1/clicks/1.wav", "zcb pack/player1/clicks/1.wav"},
           {"player1/softReleases/1.wav", "zcb pack/player1/softreleases/1.wav"},
           {"player1/microReleases/1.wav", "zcb pack/player1/microreleases/1.wav"},
           {"player2/clicks/1.wav", "zcb pack/player2/clicks/1.wav"}, {"noise.wav", "zcb pack/noise.wav"}});
    gives("noise in player1", {"p/player1/clicks/1.wav", "p/player1/noise.flac"},
          {{"player1/clicks/1.wav", "p/player1/clicks/1.wav"}, {"player1/noise.flac", "p/player1/noise.flac"}});
    gives("other spellings", {"Player 1/Soft Clicks/1.WAV", "Player 1/hard_clicks/1.Mp3", "Player 1/MICRO-RELEASES/1.aiff"},
          {{"player1/softClicks/1.wav", "Player 1/Soft Clicks/1.WAV"}, {"player1/hardClicks/1.mp3", "Player 1/hard_clicks/1.Mp3"},
           {"player1/microReleases/1.aiff", "Player 1/MICRO-RELEASES/1.aiff"}});
    gives("loose clicks", {"pack/1.wav", "pack/2.wav", "pack/background noise.wav"},
          {{"1.wav", "pack/1.wav"}, {"2.wav", "pack/2.wav"}, {"background noise.wav", "pack/background noise.wav"}});

    // ---- 3. left out
    gives("a Mac's zip, with texts",
          {"P/clicks/1.wav", "__MACOSX/P/clicks/._1.wav", "P/clicks/._2.wav", "P/.DS_Store", "P/readme.txt", "P/cover.png",
           "P/clicks/sub/3.wav", "P/clicks/wav"},
          {{"clicks/1.wav", "P/clicks/1.wav"}});
    gives("two packs: the bigger one", {"A/clicks/1.wav", "B/clicks/1.wav", "B/clicks/2.wav", "B/releases/1.wav"},
          {{"clicks/1.wav", "B/clicks/1.wav"}, {"clicks/2.wav", "B/clicks/2.wav"}, {"releases/1.wav", "B/releases/1.wav"}}, 1);
    gives("a pack's folders before more loose sounds",
          {"extras/1.wav", "extras/2.wav", "extras/3.wav", "Pack/clicks/1.wav", "Pack/releases/1.wav"},
          {{"clicks/1.wav", "Pack/clicks/1.wav"}, {"releases/1.wav", "Pack/releases/1.wav"}}, 3);

    // ---- 4. names
    gives("names that aren't paths",
          {"P/clicks/C:evil.wav", "P/clicks/CON.wav", "P/clicks/com1.wav", "P/clicks/\xD0\xA9\xD0\xB5\xD0\xBB.wav", "P/clicks/a*b?.wav",
           "P/clicks/a_b_.wav", "P/clicks/ x .wav", "P/clicks/.wav", "P/clicks/" + std::string(200, 'n') + ".wav", "P/clicks/Click.wav",
           "P/clicks/click.WAV"},
          {{"clicks/C_evil.wav", "P/clicks/C:evil.wav"}, {"clicks/sound CON.wav", "P/clicks/CON.wav"},
           {"clicks/sound com1.wav", "P/clicks/com1.wav"}, {"clicks/______.wav", "P/clicks/\xD0\xA9\xD0\xB5\xD0\xBB.wav"},
           {"clicks/a_b_.wav", "P/clicks/a*b?.wav"}, {"clicks/a_b_ 2.wav", "P/clicks/a_b_.wav"},
           {"clicks/sound  x.wav", "P/clicks/ x .wav"}, {"clicks/" + std::string(60, 'n') + ".wav", "P/clicks/" + std::string(200, 'n') + ".wav"},
           {"clicks/Click.wav", "P/clicks/Click.wav"}, {"clicks/click 2.wav", "P/clicks/click.WAV"}});
    gives("climbing out", {"P/clicks/1.wav", "../../clicks/evil.wav", "P/../../clicks/evil.wav", "/abs/clicks/1.wav", "C:/x/clicks/1.wav",
                           "P/clicks/2.wav"},
          {{"clicks/1.wav", "P/clicks/1.wav"}, {"clicks/2.wav", "P/clicks/2.wav"}}, 2);

    // ---- 5. refused
    refused("no sounds", zipOf({"readme.txt", "clicks/"}), "has no sounds in it");
    refused("a sound with nothing in it", [] {
        std::string error;
        return bundle::writeZip({{"clicks/1.wav", {}}}, error);
    }(), "has no sounds in it");
    refused("not a zip", Bytes(500, 'x'), "isn't a zip file");
    refused("nothing at all", {}, "isn't a zip file");
    {
        auto const good = zipOf({"clicks/1.wav", "notes.txt"});
        auto cut = good;
        cut.resize(good.size() - 10);
        refused("cut short", cut, "can't be read: ");
        auto bad = good;
        size_t const c = central(bad, "clicks/1.wav");
        check(c != std::string::npos, "found the sound in the zip's list");
        bad[c + 16] ^= 1;  // its CRC
        refused("a damaged sound", bad, "damaged");
        auto huge = good;
        uint32_t const big = 0x7FFFFFFF;
        std::memcpy(huge.data() + c + 24, &big, 4);
        refused("one that says it's 2 GB", huge, "");
        Files got;
        check(!run(huge, got).problem.empty() && got.empty(), "... and nothing came out of it");
        // Someone else's file in it, broken or locked: the pack is fine.
        auto note = good;
        size_t const n = central(note, "notes.txt");
        note[n + 16] ^= 1;
        note[n + 8] |= 1;
        auto const r = run(note, got);
        check(r.problem.empty() && got.size() == 1, "a broken text file doesn't spoil the pack: " + r.problem);
    }
    {
        int seen = 0;
        auto const r = clickzip::unpack(zipOf({"clicks/1.wav", "clicks/2.wav", "clicks/3.wav"}),
                                        [&](std::string const&, Bytes const&) { return ++seen < 2; });
        check(seen == 2 && r.problem == "couldn't be unpacked", "put's false stops it: " + r.problem);
    }

    if (g_failed) {
        std::printf("clickzip: %d of %d checks FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("clickzip: all %d checks passed\n", g_checks);
    return 0;
}
