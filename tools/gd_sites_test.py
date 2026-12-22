#!/usr/bin/env python3
r"""Does tools/gd_sites.py still read right? (GucciBot, 2026-12-22)

    python -I tools/gd_sites_test.py [the folder clang and lld are in] [the src folder]

GD's Mac and Android files can't be in the repo, so this makes stand-ins: small
classes with GD's names, whose functions do what GD's do with them (written from
what GD's Windows code does, nothing of it copied), compiled for all four games
(Intel and Apple silicon Macs, 64 and 32-bit Android) at two optimization
levels. The compiler says where it put each member; gd_sites.py, which isn't
told, has to find the same places, and every byte it prints has to be in the
file where it says. The Mac pair also goes through one two-part file with a
bindings file for the addresses, the Android pair through an .apk.

Then the real thing: --write puts each block into a copy of
src/core/gd_safety_sites.hpp, which has to compile as it is (against these
classes in place of Geode's bindings), and has to stop the build when one of the
numbers isn't where the classes have it.
"""
import importlib.util
import io
import os
import re
import struct
import subprocess
import sys
import tempfile
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("gd_sites", os.path.join(HERE, "gd_sites.py"))
gs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gs)

SOURCE = r"""
#define OUT __attribute__((noinline, visibility("default")))
#define INSIDE __attribute__((always_inline)) inline
typedef unsigned char u8;
typedef __UINTPTR_TYPE__ up;
extern "C" { bool gdSetting(void*, const char*); float gdRound(float); void* gdManager(); void gdText(void*, const char*);
             void gdAppend(void*, int); double gdTime(); }
struct Str { char* a; up b, c; };
struct Label { virtual void show(bool); virtual void text(const char*); };
struct Thumb { u8 pad[0x140]; float value; };

struct GJGameLevel {
    u8 a[0x2b1]; int m_levelType; u8 b[0x3e5]; int m_practiceAttempts; int m_active;
    Str m_deathsPerPercent, m_startPosDeathCounts, m_order, m_history; u8 c[0x91]; bool m_pending;
    OUT void dtBumpRun(Str& s, int a, int b);
    BUCKET void dtBumpBucket(Str& s, int a);
    OUT void dtAppendOrder(Str& s, int a, bool b);
};
struct PlayerObject { u8 a[0x7e3]; bool m_maybeCanRunIntoBlocks; u8 b[0x400]; float x, y; };
struct CheckpointObject { u8 a[0x11f1]; int f[8]; double g[4]; void* h; };
struct GJBaseGameLayer {
    virtual ~GJBaseGameLayer();
    u8 a[0x88f]; bool m_ignoreDamage; u8 b[0x33]; GJGameLevel* m_level; u8 c[0x4c1]; PlayerObject* m_player1; PlayerObject* m_player2;
    u8 d[0x2401]; bool m_isPracticeMode; int m_attempts; double m_when; void* m_startPos; bool m_isTestMode; u8 e[0x203]; float m_speedhack, m_speedhackAudio;
    int m_time;
};
struct PlayLayer : GJBaseGameLayer {
    u8 f[0x481]; CheckpointObject* m_lastSavedCheckpoint; bool m_other; bool m_ignoreDamageInAttempt, m_speedhackInAttempt; int m_lastPercent;
    Label* m_infoLabel; double m_times[4]; int m_counts[6]; int m_best;
    OUT void updateTestModeLabel(); OUT void resetLevel(); OUT void writePersistentSave(); OUT void destroyPlayer(PlayerObject*, void*);
    OUT void dtCommitPlaytime(); CELL int dtBumpCell(int x, int y, int percent); int percent();
};
struct TimeSpeedControl { virtual void v(); u8 a[0x127]; GJBaseGameLayer* m_gameLayer; Thumb* m_thumb; Label* m_label;
    OUT void timeSliderChanged(Thumb* sender); };

void GJGameLevel::dtBumpRun(Str& s, int a, int b) { gdAppend(&s, a); gdAppend(&s, b); }
void GJGameLevel::dtBumpBucket(Str& s, int a) { gdAppend(&s, a + m_levelType); }
void GJGameLevel::dtAppendOrder(Str& s, int a, bool b) { gdAppend(&s, b ? a : -a); }
int PlayLayer::dtBumpCell(int x, int y, int percent) { gdAppend(&m_counts, x); gdAppend(&m_counts, y); return percent + m_best; }
void PlayLayer::dtCommitPlaytime() { if (m_ignoreDamageInAttempt || m_speedhackInAttempt) return; m_level->m_active = int(gdTime() - m_when); }

void PlayLayer::updateTestModeLabel() {
    if (!m_infoLabel) return;
    m_infoLabel->show(m_ignoreDamageInAttempt || m_speedhackInAttempt || m_isTestMode || m_speedhack != 1.f);
    const char* t = "";
    if (m_ignoreDamage) t = "Ignore Damage";
    else if (m_ignoreDamageInAttempt) t = "Used Ignore Damage";
    else if (m_isTestMode) t = "Testmode";
    gdText(this, t);
    if (m_speedhack != 1.f || m_speedhackInAttempt) gdText(this, m_speedhack == 1.f ? "Used Speed Change" : "Speed");
    m_infoLabel->text(t);
}

void TimeSpeedControl::timeSliderChanged(Thumb* sender) {
    float const speed = gdRound((sender->value * 1.9f + 0.1f) * 10.f) / 10.f;
    m_gameLayer->m_speedhack = speed;
    m_gameLayer->m_speedhackAudio = gdSetting(gdManager(), "0174") ? 1.f : speed;
    PlayLayer* pl = *reinterpret_cast<PlayLayer**>(static_cast<u8*>(gdManager()) + 0x230);
    if (m_gameLayer == pl && speed != 1.f) pl->m_speedhackInAttempt = true;
    if (m_label) m_label->text("speed");
}

void PlayLayer::resetLevel() {
    gdText(this, "reset");
    m_level->m_active = 1;
    if (!m_isTestMode && !m_isPracticeMode) gdText(this, "first");
    bool const on = m_ignoreDamage;
    if (m_ignoreDamageInAttempt && !on) {
        m_ignoreDamageInAttempt = false;
        m_ignoreDamage = false;
        m_player1->m_maybeCanRunIntoBlocks = false;
        m_player2->m_maybeCanRunIntoBlocks = false;
        updateTestModeLabel();
    } else
        m_ignoreDamageInAttempt = on;
    m_speedhackInAttempt = m_speedhack != 1.f;
    updateTestModeLabel();
    for (int& c : m_counts) c = 0;
    m_attempts += 1;
    m_when = gdTime();
    if (m_isPracticeMode) m_level->m_practiceAttempts++;
    gdText(this, "done");
}

void PlayLayer::writePersistentSave() {
    if (m_isPracticeMode || m_isTestMode) return;
    if (gdSetting(gdManager(), "0175") && !m_level->m_active) return;
    CheckpointObject* cp = m_lastSavedCheckpoint;
    if (!cp) return;
    cp->f[0] = m_attempts; cp->g[0] = m_times[1]; cp->g[1] = m_times[2]; cp->f[1] = m_time; cp->g[2] = m_times[3];
    cp->f[2] = m_counts[0]; cp->f[3] = m_counts[1]; cp->f[4] = m_counts[2];
    gdText(cp, "write");
    cp->h = m_level;
}

void PlayLayer::destroyPlayer(PlayerObject* player, void*) {
    if (!player) return;
    gdText(this, "die");
    int const at = gdTime() > 2 ? m_time / 3 : m_best;
    if (!m_ignoreDamageInAttempt && !m_speedhackInAttempt && !m_isPracticeMode) {
        GJGameLevel* l = m_level;
        l->m_active = 2;
        if (m_startPos) l->dtBumpRun(l->m_startPosDeathCounts, m_lastPercent, at);
        else { l->dtBumpBucket(l->m_deathsPerPercent, at); l->dtAppendOrder(l->m_order, at, true); l->m_pending = true; }
    }
    dtCommitPlaytime();
    if (!m_ignoreDamageInAttempt && !m_speedhackInAttempt && !m_isPracticeMode && !m_startPos) {
        dtBumpCell(int(gdRound(player->x / 30.f)), int(gdRound(player->y / 30.f)), at);
        m_level->m_pending = true;
    }
    gdText(this, "dead");
}

#define AT(c, m) unsigned(__builtin_offsetof(c, m))
extern "C" __attribute__((used, visibility("default"))) const unsigned gbTruth[16] = {0x54524247, 0x21485455,
    AT(PlayLayer, m_ignoreDamageInAttempt), AT(PlayLayer, m_speedhackInAttempt), AT(PlayLayer, m_lastSavedCheckpoint),
    AT(GJBaseGameLayer, m_speedhack), AT(GJBaseGameLayer, m_speedhackAudio), AT(GJBaseGameLayer, m_ignoreDamage),
    AT(PlayerObject, m_maybeCanRunIntoBlocks), AT(GJGameLevel, m_practiceAttempts), AT(GJBaseGameLayer, m_isTestMode),
    AT(GJBaseGameLayer, m_level), AT(GJBaseGameLayer, m_player1), AT(GJBaseGameLayer, m_player2), 0x444e4521};
"""

TARGETS = {
    "imac": ["--target=x86_64-apple-macos11"],
    "m1": ["--target=arm64-apple-macos11"],
    "android64": ["--target=aarch64-linux-android23", "-fPIC"],
    "android32": ["--target=armv7-linux-androideabi23", "-fPIC", "-mthumb", "-mfpu=neon"],
}


def run(*a):
    r = subprocess.run(a, capture_output=True, text=True)
    if r.returncode:
        sys.exit("%s\n%s%s" % (" ".join(a), r.stdout, r.stderr))


def build(tools, work, arch, level, inline):
    src, obj = os.path.join(work, "gd.cpp"), os.path.join(work, "gd.o")
    out = os.path.join(work, "gd_%s%s%s" % (arch, level, "_in" if inline else ""))
    with open(src, "w") as f:
        f.write(SOURCE)
    run(os.path.join(tools, "clang++"), *TARGETS[arch], level, "-std=c++20", "-c", "-ffreestanding", "-fno-exceptions",
        "-fno-rtti", "-Wno-invalid-offsetof", "-DBUCKET=" + ("INSIDE" if inline else "OUT"),
        "-DCELL=" + ("INSIDE" if inline else "OUT"), src, "-o", obj)
    lld = os.path.join(tools, "lld")
    if arch in ("imac", "m1"):
        run(lld, "-flavor", "darwin", "-arch", "x86_64" if arch == "imac" else "arm64", "-dylib", "-platform_version",
            "macos", "11.0", "11.0", "-undefined", "dynamic_lookup", obj, "-o", out)
    else:
        run(lld, "-flavor", "gnu", "-shared", obj, "-o", out)
    with open(out, "rb") as f:
        return f.read()


STUBS = {  # just enough for gd_safety_sites.hpp without Geode or a C++ library for each target
    "core/platform.hpp": "#pragma once\n#define GB_GEODE6 1\n#define GB_GD2091_SITES 0\n",
    "cstdint": "#pragma once\n#include <stdint.h>\n",
    "cstddef": "#pragma once\n#include <stddef.h>\nnamespace std { using ::size_t; }\n",
    "initializer_list": "#pragma once\n#include <stddef.h>\nnamespace std { template <class E> class initializer_list {\n"
                        "const E* b; size_t n; public: constexpr initializer_list() : b(nullptr), n(0) {}\n"
                        "constexpr size_t size() const { return n; } constexpr const E* begin() const { return b; }\n"
                        "constexpr const E* end() const { return b + n; } }; }\n",
    "gd.hpp": "#pragma once\n#define BUCKET\n#define CELL\n" + SOURCE[:SOURCE.index("void GJGameLevel::dtBumpRun")],
}
for _c in ("GJBaseGameLayer", "GJGameLevel", "PlayLayer", "PlayerObject"):
    STUBS["Geode/binding/%s.hpp" % _c] = '#include "gd.hpp"\n'
GAME = {"imac": "MACOS INTEL_MAC", "m1": "MACOS ARM_MAC", "android64": "ANDROID ANDROID64", "android32": "ANDROID ANDROID32"}


def header(tools, work, src, arch, file, more):
    """The mod's own header with this file's numbers written in: does it compile, and does a wrong number stop it?"""
    root = os.path.join(work, "header")
    for name, text in STUBS.items():
        os.makedirs(os.path.dirname(os.path.join(root, name)), exist_ok=True)
        with open(os.path.join(root, name), "w") as f:
            f.write(text)
    for name in ("gd_addresses.hpp", "gd_safety_sites.hpp"):
        with open(os.path.join(src, "core", name), encoding="utf-8") as f:
            text = f.read()
        with open(os.path.join(root, "core", name), "w", encoding="utf-8") as f:
            f.write(text)
    mine = os.path.join(root, "core", "gd_safety_sites.hpp")
    main_ = os.path.join(root, "main.cpp")
    with open(main_, "w") as f:
        f.write('#include "core/gd_safety_sites.hpp"\nint n = int(gucci::gdaddr::v2091::kCheckFlags.places[0].offset);\n')
    gcc = [os.path.join(tools, "clang++"), *TARGETS[arch], "-std=c++20", "-ffreestanding", "-fsyntax-only", "-Werror",
           "-I", root, *["-DGEODE_IS_" + d for d in GAME[arch].split()], main_]
    empty = subprocess.run(gcc, capture_output=True, text=True)
    r = subprocess.run([sys.executable, "-I", os.path.join(HERE, "gd_sites.py"), file, "--slice", arch, "--write", mine]
                       + more, capture_output=True, text=True)
    good = subprocess.run(gcc, capture_output=True, text=True)
    with open(mine, encoding="utf-8") as f:
        text = f.read()
    wrong = []
    for n, _ in gs.FIELDS:
        with open(mine, "w", encoding="utf-8") as f:
            f.write(re.sub(r"(\.%s = 0x[0-9a-f]+),"  % n, r"\1 + 1,", text))
        b = subprocess.run(gcc, capture_output=True, text=True)
        if b.returncode == 0 or "isn't where GD's own code has it" not in b.stderr:
            wrong.append(n)
    return empty, r, good, text, wrong


def fat(parts):
    """The Intel and the Apple silicon file as one, the way Apple's lipo joins them."""
    head, body, at = struct.pack(">II", 0xCAFEBABE, len(parts)), b"", 0x4000
    for cpu, d in parts:
        head += struct.pack(">IIIII", cpu, 3 if cpu == 0x01000007 else 0, at, len(d), 14)
        body += d + b"\0" * (-len(d) % 0x4000)
        at = 0x4000 + len(body)
    return head + b"\0" * (0x4000 - len(head)) + body


def bro(imgs):
    """A bindings file with these files' Mac addresses, in geode-sdk/bindings' own form."""
    out = []
    for cls in sorted({n.split("::")[0] for n in gs.FUNCS}):
        out.append("class %s : cocos2d::CCObject {" % cls)
        for name in gs.FUNCS:
            c, fn = name.split("::")
            if c == cls:
                where = ", ".join("%s %#x" % (a, i.symbol(c, fn)[0]) for a, i in imgs.items())
                out.append("    virtual void %s(cocos2d::CCObject* sender, bool b) = win 0x10, %s;" % (fn, where))
        out.append("}")
    return "\n".join(out)


bad = 0


def check(what, ok, more=""):
    global bad
    bad += not ok
    print("  %-4s %s%s" % ("ok" if ok else "BAD", what, "" if ok else "   " + more))


def judge(name, where, raw, img, bro_file, inline, named=None):
    """named: the same game with its names, when this one has none (a Mac game)."""
    truth = struct.unpack_from("<12I", raw, raw.index(b"GBRTUTH!") + 8)
    want = dict(zip([n for n, _ in gs.FIELDS], truth))
    addr, lost = gs.addresses(img, bro_file)
    f = gs.solve(img, addr)
    gone, _, notes = gs.missing_functions(img, addr, f)
    check(name + ": every function is there and starts where a function does",
          not lost and all(a in img.starts for a, _ in addr.values()), str(lost))
    wrong = {n: (hex(v), hex(f.offsets[n]) if n in f.offsets else f.unsure.get(n)) for n, v in want.items()
             if f.offsets.get(n) != v}
    check(name + ": all 12 offsets are the compiler's", not wrong, "expected, found: %s" % wrong)
    check(name + ": all 6 checks have places", len(f.sites) == 6, "missing: %s %s" % (
        [k for k, _ in gs.CHECKS if k not in f.sites], f.unsure))
    text = gs.block(img, where, raw, f, gone)
    rows = re.findall(r"\{?(0x[0-9a-f]+), \{((?:0x[0-9a-f]{2}[,\s]*)+)\}", text)
    held = [img.read(int(a, 16), len(b.split(","))) == bytes(int(x, 16) for x in b.split(",")) for a, b in rows]
    check(name + ": the printed bytes are the file's (%d places)" % len(rows), len(rows) >= 6 and all(held))
    if img.arch in ("imac", "m1"):
        cell = (named or img).symbol("PlayLayer", "dtBumpCell")
        bucket = (named or img).symbol("GJGameLevel", "dtBumpBucket")
        expect = {"kDtBumpCell": None if inline else cell[0], "kDtBumpBucket": None if inline else bucket[0]}
        check(name + ": dtBumpCell and dtBumpBucket " + ("are said to be inside destroyPlayer" if inline else "are found"),
              gone == expect and not notes, "expected %s, found %s %s" % (expect, gone, notes))


def main():
    tools = sys.argv[1] if len(sys.argv) > 1 else r"C:\GeodeSDK6\llvm\bin"
    src = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, "..", "src")
    with tempfile.TemporaryDirectory() as work:
        for level in ("-O2", "-Os"):
            for inline in (False, True):
                made = {a: build(tools, work, a, level, inline) for a in TARGETS}
                tag = level + (", the two inlined" if inline else "")
                imgs = {a: gs.images(a, d)[0][2] for a, d in made.items()}
                bro_file = os.path.join(work, "test.bro")
                with open(bro_file, "w") as fh:
                    fh.write(bro({a: imgs[a] for a in ("imac", "m1")}))
                # The Mac game: one file for both, and no names in it (only where its functions start).
                both = gs.images("Geometry Dash", fat([(0x01000007, made["imac"]), (0x0100000C, made["m1"])]))
                check(tag + ": the two-part Mac file holds both", [x[2].arch for x in both] == ["imac", "m1"])
                for where, raw, img in both:
                    named = imgs[img.arch]
                    img.syms = {}
                    judge("%s %s" % (img.arch, tag), where, raw, img, bro_file, inline, named)
                buf = io.BytesIO()
                with zipfile.ZipFile(buf, "w") as z:
                    z.writestr("AndroidManifest.xml", b"\3\0\x08\0" + b"x" * 5000)
                    for a, folder in (("android64", "arm64-v8a"), ("android32", "armeabi-v7a")):
                        z.writestr("lib/%s/libcocos2dcpp.so" % folder, made[a])
                apk = gs.images("base.apk", buf.getvalue())
                check(tag + ": the .apk holds both", [x[2].arch for x in apk] == ["android64", "android32"])
                for where, raw, img in apk:
                    judge("%s %s" % (img.arch, tag), where, raw, img, None, inline)
                for arch in TARGETS:
                    file = os.path.join(work, "gd_%s%s%s" % (arch, level, "_in" if inline else ""))
                    empty, r, good, text, wrong = header(tools, work, src, arch, file, [])
                    name = "%s %s: gd_safety_sites.hpp " % (arch, tag)
                    check(name + "compiles as it is", empty.returncode == 0, empty.stderr[:600])
                    check(name + "takes the block (--write) and compiles", r.returncode == 0 and good.returncode == 0
                          and "Read from its" in text, r.stdout[-600:] + r.stderr[-600:] + good.stderr[:600])
                    check(name + "stops the build for each number that is off by one", not wrong, str(wrong))
    print("ALL OK" if not bad else "%d BAD" % bad)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
