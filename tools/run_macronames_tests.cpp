// Macro names outside the game: a path as UTF-8 text and back
// (src/tools/path_text.hpp), which names an older GucciBot garbled, and the
// one-time rename that puts them right (src/tools/macro_names.hpp), on real
// folders, with other PCs' code pages, a taken name, and a game that closes
// halfway. Presets by the name they're listed under (preset_files.hpp) too, and
// which files go with a macro (side_files.hpp). Run by run_tests.bat.
//
// Every expected name goes through Windows' own conversions here, never
// through the code that is tested.
#include "tools/macro_names.hpp"
#include "tools/path_text.hpp"
#include "tools/preset_files.hpp"
#include "tools/side_files.hpp"
#include "tools/utf8.hpp"

#define NOMINMAX
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace gucci;

static int fails = 0;
static int checks = 0;
#define CHECK(c)                                             \
    do {                                                     \
        ++checks;                                            \
        if (!(c)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #c); \
            fails++;                                         \
        }                                                    \
    } while (0)

// ---- Windows' own conversions

static std::wstring wide(std::string const& s, unsigned page, bool* ok = nullptr) {
    int const n = MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    if (ok)
        *ok = n > 0 || s.empty();
    std::wstring w((size_t)std::max(n, 0), L'\0');
    if (n > 0)
        MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), w.data(), n);
    return w;
}

static std::string utf8Of(std::wstring const& w) {
    int const n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)std::max(n, 0), '\0');
    if (n > 0)
        WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

static std::string ansiOf(std::wstring const& w, unsigned page) {
    BOOL missing = FALSE;
    int const n = WideCharToMultiByte(page, WC_NO_BEST_FIT_CHARS, w.data(), (int)w.size(), nullptr, 0, nullptr, &missing);
    if (n <= 0 || missing)
        throw std::runtime_error("not in the code page");
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(page, WC_NO_BEST_FIT_CHARS, w.data(), (int)w.size(), s.data(), n, nullptr, &missing);
    return s;
}

// What GucciBot 2.0 put on disk for a name typed in the menu, on a PC with
// this code page: std::filesystem::path(std::string) is this very call.
static std::wstring garbled(std::wstring const& typed, unsigned page, bool* ok = nullptr) {
    return wide(utf8Of(typed), page, ok);
}

// ---- the names

static std::wstring const kCyrillic = L"\u041F\u0440\u0438\u0432\u0435\u0442 \u043C\u0438\u0440";
static std::wstring const kAccents = L"\u00F1and\u00FA \u00C9p\u00E9e \u00C1";  // the last is C3 81: 81 is no letter in 1252
static std::wstring const kJapanese = L"\u65E5\u672C\u8A9E\u30C6\u30B9\u30C8";
static std::wstring const kEmoji = L"\U0001F3AE run \U0001F525";
static std::wstring const kPlain = L"Bloodbath 100% (2)";

static void helpers() {
    for (auto const& w : {kCyrillic, kAccents, kJapanese, kEmoji, kPlain, std::wstring()}) {
        CHECK(pathToString(fs::path(w)) == utf8Of(w));
        CHECK(pathFromUtf8(utf8Of(w)).native() == w);
    }
    // A whole path, and an extension put on the end of one.
    auto p = pathFromUtf8("C:\\x\\" + utf8Of(kJapanese));
    p += ".brrr";
    CHECK(p.native() == L"C:\\x\\" + kJapanese + L".brrr");
    CHECK(pathToString(p.stem()) == utf8Of(kJapanese));
    CHECK(pathToString(p.extension()) == ".brrr");
    // Every character there is, one at a time, as Windows does it.
    int wrong = 0;
    for (std::uint32_t cp = 1; cp <= 0x10FFFF; ++cp) {
        if (cp >= 0xD800 && cp < 0xE000)
            continue;
        std::wstring w;
        if (cp >= 0x10000) {
            w += (wchar_t)(0xD800 + ((cp - 0x10000) >> 10));
            w += (wchar_t)(0xDC00 + ((cp - 0x10000) & 0x3FF));
        } else {
            w += (wchar_t)cp;
        }
        auto const s = utf8Of(w);
        if (detail::narrow(w) != s || detail::widen(s) != w || !utf8::valid(s))
            ++wrong;
    }
    CHECK(wrong == 0);
    // Nothing throws, whatever the text is. (std::filesystem's own path of a
    // std::u8string throws for each of these.)
    for (std::string const& bad : {std::string("a\xFF" "b"), std::string("\xC3"), std::string("\xED\xB0\x80"),
                                   std::string("Se\xF1" "al"), std::string("\xF4\x90\x80\x80"), std::string("\xC0\xAF")}) {
        fs::path out;
        bool threw = false;
        try {
            out = pathFromUtf8(bad);
        } catch (...) {
            threw = true;
        }
        CHECK(!threw);
        CHECK(out.native().find(L'\uFFFD') != std::wstring::npos);
    }
    CHECK(pathFromUtf8("a\xFF" "b").native() == L"a\uFFFD" L"b");
    // Half a surrogate pair in a file's name.
    CHECK(pathToString(fs::path(std::wstring(L"a\xD800" L"b"))) == "a\xEF\xBF\xBD" "b");
    CHECK(pathToString(fs::path(std::wstring(L"a\xDC00"))) == "a\xEF\xBF\xBD");
    CHECK(pathToString(fs::path(std::wstring(L"\xD83C"))) == "\xEF\xBF\xBD");
}

static void rule() {
    using macronames::ungarbled;
    // Typed on a Western (1252), Russian (1251), Central European (1250),
    // Greek (1253) or Turkish (1254) PC: every one it garbled comes back.
    int tried = 0;
    for (unsigned page : {1252u, 1251u, 1250u, 1253u, 1254u, 1257u, 1258u})
        for (auto const& name : {kCyrillic, kAccents, kJapanese, kEmoji, std::wstring(L"\u00E9"), std::wstring(L"\u0416"),
                                 std::wstring(L"Pok\u00E9mon"), std::wstring(L"\u2026")}) {
            bool ok = false;
            auto const g = garbled(name, page, &ok);
            if (!ok)
                continue;  // 2.0 threw for it there: no such file
            ++tried;
            CHECK(g != name);
            auto const back = ungarbled(g, page);
            CHECK(back && back->native() == name);
            // With an extension, and as part of a longer name.
            CHECK(ungarbled(g + L".brrr", page) && ungarbled(g + L".brrr", page)->native() == name + L".brrr");
        }
    CHECK(tried > 40);
    // 1252, every one of them (this is what most PCs have).
    for (auto const& name : {kCyrillic, kAccents, kJapanese, kEmoji})
        CHECK(ungarbled(garbled(name, 1252), 1252) && ungarbled(garbled(name, 1252), 1252)->native() == name);

    // Plain names, and names that are right already: left alone.
    for (unsigned page : {1252u, 1251u, 932u, 936u, 949u, 950u, 874u})
        CHECK(!ungarbled(kPlain, page) && !ungarbled(L"", page) && !ungarbled(L"x", page));
    CHECK(!ungarbled(kAccents, 1252));
    CHECK(!ungarbled(L"Se\u00F1al.brrr", 1252) && !ungarbled(L"\u00DCbung", 1252) && !ungarbled(L"\u00C9", 1252));
    CHECK(!ungarbled(L"20\u00B0 \u00BD \u00AB\u00E0\u00BB", 1252));
    CHECK(!ungarbled(kCyrillic, 1251) && !ungarbled(L"\u0416\u0443\u043A.gdr", 1251));
    CHECK(!ungarbled(kJapanese, 932) && !ungarbled(L"\u041F\u0440\u0438\u0432\u0435\u0442", 932));
    // Right, with letters the code page doesn't have: nothing to read them as.
    CHECK(!ungarbled(kCyrillic, 1252) && !ungarbled(kJapanese, 1252) && !ungarbled(kEmoji, 1252));
    CHECK(!ungarbled(kJapanese, 1251) && !ungarbled(kCyrillic + kAccents, 1251));
    // Partly garbled: a right letter next to garbled ones isn't UTF-8.
    CHECK(!ungarbled(garbled(L"\u00E9", 1252) + L"\u00E9", 1252));
    // A PC set to UTF-8 garbled nothing.
    CHECK(!ungarbled(garbled(kAccents, 1252), CP_UTF8) && !ungarbled(kAccents, CP_UTF8));

    // Garbled twice: one step back, then the other, never two at once.
    auto const once = garbled(kAccents, 1252), twice = garbled(once, 1252);
    CHECK(ungarbled(twice, 1252) && ungarbled(twice, 1252)->native() == once);
    CHECK(ungarbled(once, 1252) && ungarbled(once, 1252)->native() == kAccents);

    // Chinese, Japanese and Korean PCs, two bytes a letter. What was typed
    // there in those letters comes back...
    tried = 0;
    for (unsigned page : {932u, 936u, 949u, 950u})
        for (auto const& name : {kJapanese, kJapanese + L"\u65E5", std::wstring(L"\u6A21\u5F0F"), std::wstring(L"\uC548\uB155"),
                                 std::wstring(L"\u4F60\u597D"), std::wstring(L"\u5927\u5B66"), kEmoji, std::wstring(L"\U0001F3AE")}) {
            bool ok = false;
            auto const g = garbled(name, page, &ok);
            std::string back1;
            try {
                back1 = ansiOf(g, page);
            } catch (...) {
            }
            if (!ok || back1 != utf8Of(name))
                continue;  // 2.0 threw for it there, or its list showed another name too
            ++tried;
            CHECK(ungarbled(g, page) && ungarbled(g, page)->native() == name);
        }
    CHECK(tried >= 8);
    // ...and a right name of a letter or two isn't taken for one. "Mode" in
    // Chinese is C4 A3 CA BD in 936: UTF-8 for two Latin letters.
    CHECK(utf8::valid(ansiOf(L"\u6A21\u5F0F", 936)));
    CHECK(!ungarbled(L"\u6A21\u5F0F", 936) && !ungarbled(L"\u6A21\u5F0F.brrr", 936));
    int chance = 0, letters = 0;
    for (int hi = 0xB0; hi <= 0xF7; ++hi)
        for (int lo = 0xA1; lo <= 0xFE; ++lo) {
            bool ok = false;
            auto const w = wide({(char)hi, (char)lo}, 936, &ok);
            if (!ok || w.empty())
                continue;
            ++letters;
            chance += utf8::valid(ansiOf(w, 936));
            CHECK(!ungarbled(w, 936));
        }
    std::printf("  936: %d of %d right one-letter names are UTF-8 by chance; none is renamed\n", chance, letters);
    CHECK(chance > 100);
    // Two right Japanese letters whose bytes are E3 81 95 5C in 932: UTF-8,
    // three bytes and a backslash. That's no file's name (and as a path it
    // would point into a folder), with | the same way.
    CHECK(utf8::valid(ansiOf(L"\u7E3A\u8868", 932)) && ansiOf(L"\u7E3A\u8868", 932).back() == '\\');
    CHECK(!ungarbled(L"\u7E3A\u8868", 932) && !ungarbled(L"\u7E3A\u8868.brrr", 932));
    CHECK(!ungarbled(wide("\xE3\x81\x95|", 932), 932));

    // Thai PCs, one byte a letter, and the letters' bytes are the ones UTF-8
    // is made of. Names that are right and read as UTF-8 by chance ("car",
    // "red", "angel"...) stay as they are; the same words garbled come back.
    for (std::wstring const& word :
         {std::wstring(L"\u0E23\u0E16"), std::wstring(L"\u0E41\u0E14\u0E07"), std::wstring(L"\u0E40\u0E17\u0E1E"),
          std::wstring(L"\u0E22\u0E01"), std::wstring(L"\u0E25\u0E07\u0E41\u0E14\u0E07"),
          std::wstring(L"\u0E23\u0E16\u0E41\u0E14\u0E07")}) {
        CHECK(utf8::valid(ansiOf(word, 874)));
        CHECK(!ungarbled(word, 874) && !ungarbled(word + L".brrr", 874) && !ungarbled(L"my " + word + L" 2.gdr", 874));
        CHECK(ungarbled(garbled(word, 874), 874) && ungarbled(garbled(word, 874), 874)->native() == word);
        CHECK(ungarbled(garbled(L"a " + word, 874) + L".brrr", 874) &&
              ungarbled(garbled(L"a " + word, 874) + L".brrr", 874)->native() == L"a " + word + L".brrr");
    }
    // Every two letters of theirs, right and garbled.
    chance = letters = 0;
    int changed = 0, lost = 0;
    auto const thai = [](wchar_t c) { return (c >= 0x0E01 && c <= 0x0E3A) || (c >= 0x0E3F && c <= 0x0E5B); };
    for (wchar_t a = 0x0E01; a <= 0x0E5B; ++a)
        for (wchar_t b = 0x0E01; b <= 0x0E5B; ++b) {
            if (!thai(a) || !thai(b))
                continue;
            std::wstring const word{a, b};
            ++letters;
            chance += utf8::valid(ansiOf(word, 874));
            changed += ungarbled(word, 874).has_value();
            auto const back = ungarbled(garbled(word, 874), 874);
            lost += !back || back->native() != word;
        }
    std::printf("  874: %d of %d right two-letter names are UTF-8 by chance; %d renamed\n", chance, letters, changed);
    CHECK(letters == 87 * 87 && chance > 500 && changed == 0 && lost == 0);
    // Other letters garbled there: known by a control character, which no
    // right name has. Without one it can't be told from Thai, and stays.
    for (auto const& name : {kCyrillic, kAccents, kJapanese, kEmoji})
        CHECK(ungarbled(garbled(name, 874), 874) && ungarbled(garbled(name, 874), 874)->native() == name);
    CHECK(!ungarbled(garbled(L"Pok\u00E9mon", 874), 874));
    // Garbled twice there: one step.
    {
        std::wstring const name = L"\u0E41\u0E14\u0E07";
        auto const one = garbled(name, 874), two = garbled(one, 874);
        CHECK(ungarbled(two, 874) && ungarbled(two, 874)->native() == one);
    }

    // This PC's own code page is what 0 means.
    if (GetACP() == 1252)
        CHECK(ungarbled(garbled(kCyrillic, 1252)) && ungarbled(garbled(kCyrillic, 1252))->native() == kCyrillic);
}

static void savedNames() {
    using macronames::fromSaved;
    using macronames::oldSpelling;
    // Saved for a garbled file: UTF-8 already, and that file's name now.
    CHECK(fromSaved(utf8Of(kCyrillic), 1252) == utf8Of(kCyrillic));
    CHECK(fromSaved("Bloodbath", 1252) == "Bloodbath" && fromSaved("", 1252).empty());
    // Saved for a file whose name was right: its ANSI bytes.
    CHECK(fromSaved(ansiOf(kAccents, 1252), 1252) == utf8Of(kAccents));
    CHECK(fromSaved(ansiOf(kCyrillic, 1251), 1251) == utf8Of(kCyrillic));
    CHECK(fromSaved(ansiOf(kJapanese, 932), 932) == utf8Of(kJapanese));
    // Again and again gives the same (it's read at every launch).
    CHECK(fromSaved(fromSaved(ansiOf(kAccents, 1252), 1252), 1252) == utf8Of(kAccents));
    // Bytes that are nothing at all still give text.
    CHECK(utf8::valid(fromSaved("\xFF\xFE\x81", 932)) && utf8::valid(fromSaved("\xFF\xFE\x81", 1252)));

    // The old key of something saved under a macro's name.
    CHECK(oldSpelling(utf8Of(L"Se\u00F1al"), 1252) == std::optional<std::string>("Se\xF1" "al"));
    CHECK(!oldSpelling("Bloodbath", 1252) && !oldSpelling(utf8Of(kJapanese), 1252));
    // A macro left with its garbled name was called what it was meant to be.
    CHECK(oldSpelling(utf8Of(garbled(kAccents, 1252)), 1252) == std::optional<std::string>(utf8Of(kAccents)));

    if (GetACP() == 1252) {
        // A file that comes in: from a 2.0 PC, right, or not in the page.
        CHECK(macronames::nameOf(garbled(kJapanese, 1252)) == utf8Of(kJapanese));
        CHECK(macronames::nameOf(kJapanese) == utf8Of(kJapanese));
        CHECK(macronames::nameOf(kAccents) == utf8Of(kAccents));
        CHECK(macronames::nameOf(kPlain) == utf8Of(kPlain));
    }
}

// ---- the one-time rename, on real folders

struct Folder {
    fs::path root, replays, note;
    std::vector<std::string> log;

    explicit Folder(char const* name) {
        root = fs::temp_directory_path() / "gb_macronames_test" / name;
        std::error_code ec;
        fs::remove_all(root, ec);
        replays = root / "replays";
        note = root / "macro_names.txt";
        for (char const* d : {"sidecars", "exports", "imported", "converted"})
            fs::create_directories(replays / d);
    }
    ~Folder() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    void put(std::wstring const& file, std::string const& text) const {
        std::ofstream(replays / file, std::ios::binary) << text;
    }
    // Every file under replays, and what's in it.
    std::map<std::wstring, std::string> all() const {
        std::map<std::wstring, std::string> out;
        for (auto const& e : fs::recursive_directory_iterator(replays))
            if (e.is_regular_file()) {
                std::ifstream f(e.path(), std::ios::binary);
                out[e.path().lexically_relative(replays).native()] =
                    std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            }
        return out;
    }
    macronames::RepairResult run(int dieAfter = -1, unsigned page = 1252) {
        macronames::RepairOptions o;
        o.codePage = page;
        o.dieAfter = dieAfter;
        o.log = [this](std::string const& line) { log.push_back(line); };
        return macronames::repairOnce(replays, note, o);
    }
    std::string noteText() const {
        std::ifstream f(note, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }
};

static bool has(std::string const& text, std::string const& part) {
    return text.find(part) != std::string::npos;
}

using Files = std::map<std::wstring, std::string>;

// A player's folder: what goes in, and what has to come out.
static void playersFolder(Folder& f, Files& want, std::vector<std::wstring> const& names) {
    auto const both = [&](std::wstring const& from, std::wstring const& to, std::string const& text) {
        f.put(from, text);
        want[to] = text;
    };
    int n = 0;
    auto const text = [&n](char const* what) { return std::string(what) + " " + std::to_string(++n); };
    for (auto const& name : names) {
        auto const g = garbled(name, 1252);
        both(g + L".jupiter", name + L".jupiter", text("macro"));
        both(g + L".jupiter.bak", name + L".jupiter.bak", text("backup"));
        for (wchar_t const* side : {L".fwac", L".fw", L".path", L".trainer", L".bak.fwac", L".bak.fw"})
            both(L"sidecars\\" + g + L".jupiter" + side, L"sidecars\\" + name + L".jupiter" + side, text("side"));
        // The same name under another theme, and a custom theme's extension.
        both(g + L".brrr", name + L".brrr", text("macro"));
        both(g + L".brrr.1x", name + L".brrr.1x", text("old 1.x"));
        both(L"sidecars\\" + g + L".brrr.path", L"sidecars\\" + name + L".brrr.path", text("side"));
        both(g + L".mytheme7", name + L".mytheme7", text("macro"));
        // Side files from before they had a folder.
        both(g + L".mytheme7.trainer", name + L".mytheme7.trainer", text("side"));
        // One macro exported as three formats. The second one's name starts
        // with the first one's, and it still isn't a side file of it.
        for (wchar_t const* as : {L".gdr", L".gdr.json", L".slc"})
            both(L"exports\\" + g + as, L"exports\\" + name + as, text("export"));
    }
    // Names that are right, plain ones, and folders nobody garbled in.
    for (std::wstring const& same :
         {std::wstring(L"Bloodbath.brrr"), std::wstring(L"Bloodbath.brrr.bak"), std::wstring(L"sidecars\\Bloodbath.brrr.fwac"),
          std::wstring(L"Se\u00F1al.brrr"), std::wstring(L"sidecars\\Se\u00F1al.brrr.fwac"), kJapanese + L" 2.brrr",
          L"sidecars\\" + kJapanese + L" 2.brrr.path", std::wstring(L"exports\\Se\u00F1al.slc"),
          L"imported\\2026-12-01 " + garbled(kAccents, 1252) + L".gdr", std::wstring(L"imported\\index.json"),
          L"converted\\" + garbled(kAccents, 1252) + L".gdr",
          // its macro is gone: nobody reads it
          L"sidecars\\" + garbled(L"gone \u00E9", 1252) + L".brrr.fwac"})
        both(same, same, text("same"));
    // Garbled twice: one step.
    auto const once = garbled(L"deux \u00E9", 1252), twice = garbled(once, 1252);
    both(twice + L".brrr", once + L".brrr", text("twice"));
    both(L"sidecars\\" + twice + L".brrr.fwac", L"sidecars\\" + once + L".brrr.fwac", text("twice"));
    // Taken: the macro's own name...
    auto const t1 = garbled(L"pris \u00E9", 1252);
    both(t1 + L".brrr", t1 + L".brrr", text("left"));
    both(L"sidecars\\" + t1 + L".brrr.fwac", L"sidecars\\" + t1 + L".brrr.fwac", text("left"));
    both(L"pris \u00E9.brrr", L"pris \u00E9.brrr", text("the right one"));
    // ...an export's own...
    both(L"exports\\" + t1 + L".gdr.json", L"exports\\" + t1 + L".gdr.json", text("left"));
    both(L"exports\\pris \u00E9.gdr.json", L"exports\\pris \u00E9.gdr.json", text("the right one"));
    // ...only a side file's, and only by capitals (one name to Windows).
    auto const t2 = garbled(L"pris2 \u00E9", 1252);
    both(t2 + L".brrr", t2 + L".brrr", text("left"));
    both(t2 + L".brrr.bak", t2 + L".brrr.bak", text("left"));
    both(L"sidecars\\" + t2 + L".brrr.trainer", L"sidecars\\" + t2 + L".brrr.trainer", text("left"));
    both(L"sidecars\\PRIS2 \u00C9.brrr.trainer", L"sidecars\\PRIS2 \u00C9.brrr.trainer", text("somebody's"));
    // A backup whose macro was deleted: renamed, but never handed to
    // another macro.
    both(garbled(L"seul \u00E9", 1252) + L".brrr.bak", L"seul \u00E9.brrr.bak", text("backup"));
    both(garbled(L"seul2 \u00E9", 1252) + L".brrr.bak", garbled(L"seul2 \u00E9", 1252) + L".brrr.bak", text("backup"));
    both(L"seul2 \u00E9.brrr", L"seul2 \u00E9.brrr", text("another macro"));
    // A folder with the macro's name is no file in the way.
    fs::create_directories(f.replays / L"dossier \u00E9");
    both(garbled(L"dossier \u00E9", 1252) + L".brrr", L"dossier \u00E9.brrr", text("macro"));
}

static void rename() {
    {
        Folder f("whole");
        Files want;
        playersFolder(f, want, {kCyrillic, kAccents, kJapanese, kEmoji});
        auto const r = f.run();
        CHECK(f.all() == want);
        CHECK(r.ran && !r.died && r.waiting == 0);
        // 4 names x (3 macros + 3 exports), garbled twice, the backup on its
        // own, the one with the folder; 4 left.
        CHECK(r.renamed == 4 * 6 + 3);
        CHECK(r.left == 4);
        CHECK((int)f.log.size() == r.renamed + r.left);
        auto const said = [&f](std::string const& a, std::string const& b) {
            int n = 0;
            for (auto const& line : f.log)
                n += has(line, a) && has(line, b);
            return n;
        };
        CHECK(said("\"" + utf8Of(garbled(kCyrillic, 1252)) + ".jupiter\"",
                   "is \"" + utf8Of(kCyrillic) + ".jupiter\" now, and the 7 files that go with it") == 1);
        CHECK(said(utf8Of(garbled(L"pris \u00E9", 1252)) + ".brrr\" stays as it is", "is there already") == 1);
        for (auto const& line : f.log)
            CHECK(utf8::valid(line));
        CHECK(has(f.noteText(), "state\tdone\n") && has(f.noteText(), "\nrenamed\t") && has(f.noteText(), "\nleft\t"));
        // Never again: not the one garbled twice, not a new one.
        f.put(garbled(L"tard \u00E9", 1252) + L".brrr", "later");
        want[garbled(L"tard \u00E9", 1252) + L".brrr"] = "later";
        auto const again = f.run();
        CHECK(!again.ran && again.renamed == 0 && f.all() == want);
    }
    // The game closes after every single rename there is, once and then twice
    // in a row: the launch after it ends up in the same place.
    {
        // A name's own files, the one garbled twice, the backup on its own
        // and the one with the folder.
        int const total = (8 + 3 + 2 + 3) + 2 + 1 + 1;
        {
            Folder f("lives");
            Files want;
            playersFolder(f, want, {kAccents});
            CHECK(!f.run(total).died && f.all() == want);
        }
        for (int k = 0; k < total; ++k) {
            Folder f("dies");
            Files want;
            playersFolder(f, want, {kAccents});
            auto const died = f.run(k);
            CHECK(died.died && has(f.noteText(), "state\tworking\n"));
            if (k % 2) {
                auto const second = f.run(1);
                CHECK(second.died || k == total - 1);
            }
            auto const r = f.run();
            CHECK(f.all() == want);
            CHECK(!r.died && r.waiting == 0 && has(f.noteText(), "state\tdone\n"));
            CHECK(!f.run().ran);
        }
        std::printf("  the game closed after each of %d renames: all finished the same\n", total);
    }
    // A file in use can't be renamed now: that macro waits whole, the others
    // don't, and the next launch gets it.
    {
        Folder f("busy");
        auto const g = garbled(kAccents, 1252), h = garbled(kCyrillic, 1252);
        f.put(g + L".brrr", "m");
        f.put(g + L".brrr.bak", "b");
        f.put(L"sidecars\\" + g + L".brrr.fwac", "w");
        f.put(L"sidecars\\" + g + L".brrr.path", "p");
        f.put(h + L".brrr", "m2");
        HANDLE const held = CreateFileW((f.replays / (g + L".brrr.bak")).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                        OPEN_EXISTING, 0, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
        auto const r = f.run();
        CHECK(r.waiting == 1 && r.renamed == 1);
        Files want = {{g + L".brrr", "m"},
                      {g + L".brrr.bak", "b"},
                      {L"sidecars\\" + g + L".brrr.fwac", "w"},
                      {L"sidecars\\" + g + L".brrr.path", "p"},
                      {kCyrillic + L".brrr", "m2"}};
        CHECK(f.all() == want);
        CHECK(has(f.noteText(), "state\tworking\n"));
        CloseHandle(held);
        auto const r2 = f.run();
        CHECK(r2.renamed == 1 && r2.waiting == 0);
        want = {{kAccents + L".brrr", "m"},
                {kAccents + L".brrr.bak", "b"},
                {L"sidecars\\" + kAccents + L".brrr.fwac", "w"},
                {L"sidecars\\" + kAccents + L".brrr.path", "p"},
                {kCyrillic + L".brrr", "m2"}};
        CHECK(f.all() == want);
        CHECK(!f.run().ran);
    }
    // Two garbled names Windows takes for one: the first gets it.
    {
        Folder f("capitals");
        f.put(garbled(L"\u00C9T\u00C9", 1252) + L".brrr", "big");
        f.put(garbled(L"\u00E9t\u00E9", 1252) + L".brrr", "small");
        auto const r = f.run();
        CHECK(r.renamed == 1 && r.left == 1 && f.all().size() == 2);
        std::set<std::string> texts;
        for (auto const& [name, text] : f.all())
            texts.insert(text);
        CHECK(texts == std::set<std::string>({"big", "small"}));
    }
    // A side file with other capitals than its macro's: 2.0 makes them. A
    // macro saved over keeps its name while its backup and Calculate's file
    // get the one just typed, and the list's Rename leaves the backup's as it
    // was. To Windows it's one name, so 2.0 found them all. They move with the
    // macro and get its capitals.
    {
        Folder f("othercapitals");
        Files want;
        auto const both = [&](std::wstring const& from, std::wstring const& to, std::string const& text) {
            f.put(from, text);
            want[to] = text;
        };
        // Saved over as "Run", then Calculate.
        auto const run = garbled(L"\u00C9p\u00E9e run", 1252), Run = garbled(L"\u00C9p\u00E9e Run", 1252);
        both(run + L".jupiter", L"\u00C9p\u00E9e run.jupiter", "a macro");
        both(Run + L".jupiter.bak", L"\u00C9p\u00E9e run.jupiter.bak", "a backup");
        both(L"sidecars\\" + Run + L".jupiter.fwac", L"sidecars\\\u00C9p\u00E9e run.jupiter.fwac", "a windows");
        both(L"sidecars\\" + run + L".jupiter.path", L"sidecars\\\u00C9p\u00E9e run.jupiter.path", "a path");
        // Renamed in the list from "run" to "Run".
        auto const old = garbled(L"\u00E9t\u00E9 run", 1252), now = garbled(L"\u00E9t\u00E9 Run", 1252);
        both(now + L".brrr", L"\u00E9t\u00E9 Run.brrr", "b macro");
        both(old + L".brrr.bak", L"\u00E9t\u00E9 Run.brrr.bak", "b backup");
        both(L"sidecars\\" + now + L".brrr.bak.fwac", L"sidecars\\\u00E9t\u00E9 Run.brrr.bak.fwac", "b backup's windows");
        // Two letters that are one only while they're garbled: C3 8A and C3 9A
        // are the small and the capital of one letter in 1252.
        both(garbled(L"\u00CA", 1252) + L".brrr", L"\u00CA.brrr", "c macro");
        both(L"sidecars\\" + garbled(L"\u00DA", 1252) + L".brrr.fwac", L"sidecars\\\u00CA.brrr.fwac", "c windows");
        // A plain macro's are nobody's business here.
        both(L"Bloodbath.brrr", L"Bloodbath.brrr", "d macro");
        both(L"sidecars\\BLOODBATH.brrr.fwac", L"sidecars\\BLOODBATH.brrr.fwac", "d windows");
        auto const r = f.run();
        CHECK(f.all() == want);
        CHECK(r.renamed == 3 && r.left == 0 && r.waiting == 0 && f.log.size() == 3);
        int all = 0;
        for (auto const& line : f.log)
            all += has(line, "run.jupiter\" now, and the 3 files") || has(line, "Run.brrr\" now, and the 2 files") ||
                   has(line, ".brrr\" now, and the file");
        CHECK(all == 3);
    }
    // The note can't be written: nothing moves.
    {
        Folder f("nonote");
        f.put(garbled(kAccents, 1252) + L".brrr", "m");
        auto const before = f.all();
        fs::create_directories(f.note);
        auto const r = f.run();
        CHECK(!r.ran && r.renamed == 0 && f.all() == before && f.log.size() == 1);
        fs::remove(f.note);
        CHECK(f.run().renamed == 1);
    }
    // A note that isn't one, or is cut short: the folder is looked through
    // again.
    for (char const* junk : {"", "hello", "GBNAMES\t1\nstate\tdone\n", "GBNAMES\t1\nstate\tworking\nmacro\tx\n",
                             "GBNAMES\t1\nend\n"}) {
        Folder f("junk");
        f.put(garbled(kAccents, 1252) + L".brrr", "m");
        std::ofstream(f.note, std::ios::binary) << junk;
        CHECK(f.run().renamed == 1);
        CHECK(f.all().count(kAccents + L".brrr") == 1);
    }
    // Nothing to do: remembered, and no line in the log. No folder at all.
    {
        Folder f("nothing");
        f.put(L"Bloodbath.brrr", "m");
        CHECK(!f.run().ran && f.log.empty() && has(f.noteText(), "state\tdone\n"));
        Folder g("nofolder");
        fs::remove_all(g.replays);
        CHECK(!g.run().ran && g.log.empty() && has(g.noteText(), "state\tdone\n"));
    }
    // A PC set to UTF-8: nothing moves and nothing is remembered.
    {
        Folder f("utf8pc");
        f.put(garbled(kAccents, 1252) + L".brrr", "m");
        CHECK(!f.run(-1, CP_UTF8).ran && !fs::exists(f.note) && f.all().count(garbled(kAccents, 1252) + L".brrr") == 1);
    }
    // A Japanese PC's folder.
    {
        Folder f("japan");
        std::wstring name = L"\u5927\u5B66";
        auto const g = garbled(name, 932);
        CHECK(!g.empty());
        f.put(g + L".brrr", "m");
        f.put(L"sidecars\\" + g + L".brrr.fwac", "w");
        f.put(L"\u65E5\u672C.brrr", "right");
        CHECK(f.run(-1, 932).renamed == 1);
        CHECK((f.all() == Files{{name + L".brrr", "m"}, {L"sidecars\\" + name + L".brrr.fwac", "w"}, {L"\u65E5\u672C.brrr", "right"}}));
    }
    // A Thai PC's folder: two that are right (they read as UTF-8 by chance),
    // each with a side file, and one that's garbled.
    {
        Folder f("thailand");
        std::wstring const red = L"\u0E41\u0E14\u0E07", car = L"\u0E23\u0E16";
        auto const g = garbled(car + L" " + red, 874);
        Files const right = {{red + L".brrr", "m1"},
                             {L"sidecars\\" + red + L".brrr.fwac", "w1"},
                             {car + L".gdr", "m2"},
                             {L"exports\\" + car + L".gdr", "e2"}};
        for (auto const& [name, text] : right)
            f.put(name, text);
        f.put(g + L".brrr", "m3");
        f.put(L"sidecars\\" + g + L".brrr.fwac", "w3");
        CHECK(f.run(-1, 874).renamed == 1 && f.log.size() == 1);
        auto want = right;
        want[car + L" " + red + L".brrr"] = "m3";
        want[L"sidecars\\" + car + L" " + red + L".brrr.fwac"] = "w3";
        CHECK(f.all() == want);
    }
    // A lot of macros don't hold the launch up.
    {
        Folder f("many");
        int const lots = 300;
        for (int i = 0; i < lots; ++i) {
            auto const g = garbled(kAccents + std::to_wstring(i), 1252);
            f.put(g + L".brrr", "m");
            f.put(L"sidecars\\" + g + L".brrr.fwac", "w");
        }
        auto const t0 = std::chrono::steady_clock::now();
        auto const r = f.run();
        auto const ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        CHECK(r.renamed == lots && r.left == 0);
        auto const t1 = std::chrono::steady_clock::now();
        f.run();
        auto const ms2 = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
        std::printf("  %d macros with a side file each: %.0f ms, and %.1f ms at the launches after\n", lots, ms, ms2);
    }
}

// ---- preset files by the name the menu shows (src/tools/preset_files.hpp)

static void presets() {
    Folder f("presets");
    auto const dir = f.root / "presets";
    // No folder yet.
    CHECK(presetfiles::in(dir).empty());
    CHECK(presetfiles::fileOf(dir, utf8Of(kJapanese)) == dir / (kJapanese + L".json"));

    fs::create_directories(dir / L"a folder.json");
    auto const put = [&](std::wstring const& name) { std::ofstream(dir / name, std::ios::binary) << "{}"; };
    std::map<std::string, std::wstring> want;  // the name it's listed by, and its file
    for (auto const& w : {kCyrillic, kAccents, kJapanese, kEmoji, kPlain}) {
        put(w + L".json");
        want[utf8Of(w)] = w + L".json";
    }
    put(L"notes.txt");
    // One an older version garbled, under the name it was given then.
    std::wstring const old = L"\u00FCber";
    bool const western = GetACP() == 1252;
    if (western) {
        put(garbled(old, 1252) + L".json");
        want[utf8Of(old)] = garbled(old, 1252) + L".json";
    }
    auto const listed = [&] {
        std::map<std::string, std::wstring> out;
        for (auto const& p : presetfiles::in(dir))
            CHECK(out.emplace(p.name, p.file.filename().native()).second);
        return out;
    };
    CHECK(listed() == want);
    for (auto const& [name, file] : want)
        CHECK(presetfiles::fileOf(dir, name) == dir / file);
    CHECK(presetfiles::fileOf(dir, "new") == dir / L"new.json");
    // Both spellings there: the right one.
    if (western) {
        put(old + L".json");
        CHECK(presetfiles::fileOf(dir, utf8Of(old)) == dir / (old + L".json"));
    }
}

// ---- the files that go with a macro (src/tools/side_files.hpp)

// Their names in the sidecars folder, and what comes after the macro's name.
static std::map<std::wstring, std::wstring> sideFiles(Folder const& f, std::wstring const& macro) {
    std::map<std::wstring, std::wstring> out;
    for (auto const& side : sidefiles::of(f.replays / macro, {".brrr", ".jupiter"}))
        out[side.path.filename().native()] = side.rest;
    return out;
}

// Makes capitals count in a folder, as they do on iOS and in most folders of
// Android and Linux. False where Windows won't (it needs Windows' Linux part).
static bool capitalsCount(fs::path const& dir) {
    HANDLE const h = CreateFileW(dir.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    FILE_CASE_SENSITIVE_INFO info{FILE_CS_FLAG_CASE_SENSITIVE_DIR};
    bool const ok = SetFileInformationByHandle(h, FileCaseSensitiveInfo, &info, sizeof info) != 0;
    CloseHandle(h);
    return ok;
}

static void companions() {
    using Side = std::map<std::wstring, std::wstring>;
    // No macro there, and no folder either.
    {
        Folder f("noside");
        CHECK(sideFiles(f, L"run.brrr").empty());
        fs::remove_all(f.replays);
        CHECK(sideFiles(f, L"run.brrr").empty());
    }
    // Windows: "run" saved over as "Run" (its file keeps its name), then
    // Calculate. One macro, whichever way its name is written.
    {
        Folder f("capitals");
        f.put(L"run.brrr", "m");
        for (wchar_t const* s : {L"run.brrr.path", L"Run.brrr.fwac", L"RUN.BRRR.bak.fwac", L"run.brrr.start",
                                 L"runner.brrr.fwac", L"run 2.brrr.fwac", L"run.jupiter.fwac", L"brrr.fwac", L"run.brrr"})
            f.put(L"sidecars\\" + std::wstring(s), "s");
        Side const want = {{L"run.brrr.path", L".path"},
                           {L"Run.brrr.fwac", L".fwac"},
                           {L"RUN.BRRR.bak.fwac", L".bak.fwac"},
                           {L"run.brrr.start", L".start"}};
        CHECK(sideFiles(f, L"run.brrr") == want);
        CHECK(sideFiles(f, L"Run.brrr") == want);
        CHECK((sideFiles(f, L"run.jupiter") == Side{{L"run.jupiter.fwac", L".fwac"}}));
        CHECK((sideFiles(f, L"RUNNER.brrr") == Side{{L"runner.brrr.fwac", L".fwac"}}));
        CHECK(sideFiles(f, L"ru.brrr").empty());
        // The macro is gone (Delete), or has its new name (Rename), by then.
        fs::remove(f.replays / L"run.brrr");
        CHECK(sideFiles(f, L"run.brrr") == want);
    }
    // Letters outside ASCII have capitals too.
    {
        Folder f("capitals2");
        std::wstring const plain = L"\u043F\u0440\u0438 \u00E9", capital = L"\u041F\u0440\u0438 \u00C9";
        f.put(L"sidecars\\" + capital + L".brrr.fwac", "s");
        CHECK((sideFiles(f, plain + L".brrr") == Side{{capital + L".brrr.fwac", L".fwac"}}));
    }
    // A macro called "run.brrr.copy" is another one than "run".
    {
        Folder f("another");
        for (wchar_t const* s : {L"run.brrr", L"run.brrr.bak", L"run.brrr.copy.brrr"})
            f.put(s, "m");
        for (wchar_t const* s : {L"run.brrr.fwac", L"run.brrr.bak.fwac", L"run.brrr.copy.brrr.fwac",
                                 L"Run.brrr.Copy.brrr.bak.fwac", L"run.brrr.old.brrr.path"})
            f.put(L"sidecars\\" + std::wstring(s), "s");
        CHECK((sideFiles(f, L"run.brrr") == Side{{L"run.brrr.fwac", L".fwac"},
                                                 {L"run.brrr.bak.fwac", L".bak.fwac"},
                                                 {L"run.brrr.old.brrr.path", L".old.brrr.path"}}));  // nobody else's
        CHECK((sideFiles(f, L"run.brrr.copy.brrr") == Side{{L"run.brrr.copy.brrr.fwac", L".fwac"},
                                                           {L"Run.brrr.Copy.brrr.bak.fwac", L".bak.fwac"}}));
    }
    // Where capitals count, "run" and "Run" are two macros.
    {
        Folder f("counted");
        if (!capitalsCount(f.replays) || !capitalsCount(f.replays / "sidecars")) {
            std::printf("  (this PC can't make a folder where capitals count: that part is skipped)\n");
            return;
        }
        for (wchar_t const* s : {L"run.brrr", L"Run.brrr", L"sidecars\\run.brrr.fwac", L"sidecars\\Run.brrr.fwac",
                                 L"sidecars\\Run.brrr.path"})
            f.put(s, "s");
        CHECK((sideFiles(f, L"run.brrr") == Side{{L"run.brrr.fwac", L".fwac"}}));
        CHECK((sideFiles(f, L"Run.brrr") == Side{{L"Run.brrr.fwac", L".fwac"}, {L"Run.brrr.path", L".path"}}));
        std::printf("  a folder where capitals count: checked\n");
    }
}

int main() {
    helpers();
    rule();
    savedNames();
    rename();
    presets();
    companions();
    std::error_code ec;
    fs::remove_all(fs::temp_directory_path() / "gb_macronames_test", ec);
    if (fails) {
        std::printf("macro names: %d of %d checks FAILED\n", fails, checks);
        return 1;
    }
    std::printf("macro names: all %d checks passed\n", checks);
    return 0;
}
