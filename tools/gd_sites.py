#!/usr/bin/env python3
r"""Reads the numbers safe mode needs out of GD 2.2091's own file for macOS and
Android, and prints them as src/core/gd_safety_sites.hpp wants them
(GucciBot, 2026-12-22).

    python -I tools/gd_sites.py FILE
        For every game in FILE: what was found, and that platform's block for
        gd_safety_sites.hpp, ready to paste over the empty one.
    python -I tools/gd_sites.py FILE --look
        The same, plus what to look for in each function and everything it
        reads and writes through `this`: to check the answers by eye.
    python -I tools/gd_sites.py FILE --write src/core/gd_safety_sites.hpp
        Puts the block in there itself (only when nothing is missing).
    python -I tools/gd_sites.py FILE --func PlayLayer::resetLevel
    python -I tools/gd_sites.py FILE --at 0x505f03 --len 0x60
        One function, or one place, disassembled, with `this` followed.

FILE is the Mac game ("Geometry Dash", in Geometry Dash.app/Contents/MacOS; the
Intel and the Apple silicon game are both in it), Android's libcocos2dcpp.so,
or an .apk or .zip one of them is in. It is only read: nothing in it is run,
unpacked to disk or written. (GD's Windows .exe works too. Its numbers are
known, in core/gd_addresses.hpp, so it shows whether the rules below still find
the right ones.)

    --slice imac|m1|android64|android32|win   only this one
    --bro GeometryDash.bro                    a bindings file to take the Mac's
                                              addresses from (else the built-in
                                              ones, BINDINGS below)
    --bindings plSpeedChanged=0x39fa,...      offsets to compare with (what the
                                              mod's log says the bindings use)

How it finds them. Nothing here goes by an offset it was told: each number is
taken from what GD's code does with it (RULES), so it can disagree with the
bindings, and then says so. An answer it isn't sure of is printed as a list
with a question mark and left out of the block: read that function with --look.

Needs capstone (pip install capstone).
"""
import argparse
import array
import bisect
import hashlib
import io
import os
import re
import struct
import sys
import zipfile

import capstone as cs

# ---- What is looked for -----------------------------------------------------

# The functions, with their addresses in the Mac game (geode-sdk/bindings
# 6a18740c, bindings/2.2091/GeometryDash.bro) and the Windows one. Android's
# libcocos2dcpp.so names every one of them itself.
BINDINGS = "6a18740c"
FUNCS = {  # name: (imac, m1, win)
    "PlayLayer::updateTestModeLabel": (0x80540, 0x76FFC, 0x505ED0),
    "PlayLayer::resetLevel": (0x8C6F0, 0x81D7C, 0x518C00),
    "PlayLayer::writePersistentSave": (0x8B870, 0x80F3C, 0x517F10),
    "PlayLayer::destroyPlayer": (0x877F0, 0x7D960, 0x512390),
    "PlayLayer::dtCommitPlaytime": (0x9603B0, 0x83E0C0, 0x51E8E0),
    "GJGameLevel::dtBumpRun": (0x585850, 0x4D6DB0, 0x2653F0),
    "GJGameLevel::dtAppendOrder": (0x5863E0, 0x4D76B8, 0x265680),
    "TimeSpeedControl::timeSliderChanged": (0x977B30, 0x85236C, 0x66DC50),
}

# The numbers, in the order of gd_safety_sites.hpp's FileOffsets, with the
# bindings' name for each.
FIELDS = [
    ("plIgnoreDamageUsed", "PlayLayer::m_ignoreDamageInAttempt"),
    ("plSpeedChanged", "PlayLayer::m_speedhackInAttempt"),
    ("plSaveCheckpoint", "PlayLayer::m_lastSavedCheckpoint"),
    ("gblSpeed", "GJBaseGameLayer::m_speedhack"),
    ("gblMusicSpeed", "GJBaseGameLayer::m_speedhackAudio"),
    ("gblIgnoreDamage", "GJBaseGameLayer::m_ignoreDamage"),
    ("playerIgnoreDamage", "PlayerObject::m_maybeCanRunIntoBlocks"),
    ("levelPracticeAttempts", "GJGameLevel::m_practiceAttempts"),
    ("gblTestMode", "GJBaseGameLayer::m_isTestMode"),
    ("gblLevel", "GJBaseGameLayer::m_level"),
    ("gblPlayer1", "GJBaseGameLayer::m_player1"),
    ("gblPlayer2", "GJBaseGameLayer::m_player2"),
]

# What to look for in each function, by eye (--look), as GD's Windows code has
# it. The compiler's order can differ from platform to platform; what is read
# and written doesn't.
LOOK = {
    "PlayLayer::updateTestModeLabel":
        "Leaves if the label isn't there, then shows it if any of these is set, read one after the other: a byte "
        "(this attempt used Ignore Damage), THE NEXT BYTE (this attempt changed GD's speed), a byte somewhere else "
        "(test mode), a float that isn't 1 (GD's speed). Further down one more byte picks the text 'Ignore Damage' "
        "(Ignore Damage is on), before the first one picks 'Used Ignore Damage'.",
    "TimeSpeedControl::timeSliderChanged":
        "Works out the speed from the slider's value (x1.9 + 0.1, rounded to 0.1), then writes it as a float through "
        "a pointer kept in `this` (the game layer), and writes the music's right behind it, 4 bytes on. Then it sets "
        "the level's 'changed GD's speed' byte.",
    "PlayLayer::resetLevel":
        "Turning Ignore Damage off: if this attempt used it and it's off now, it clears that byte, the layer's own "
        "switch, and one byte in each player (two pointers next to each other in `this`, the same offset in both); "
        "then calls updateTestModeLabel. Further down, in practice, it adds 1 to a whole number in the level (a "
        "pointer in `this`): the practice attempts.",
    "PlayLayer::writePersistentSave":
        "Reads a pointer kept in `this` (the checkpoint the save is made from), leaves if it's empty, then copies "
        "one field after another from `this` into it. That pointer is the one: nothing else read here is written to.",
    "PlayLayer::destroyPlayer":
        "The death tracker, behind the two bytes of updateTestModeLabel: dtBumpRun or dtBumpBucket (both take the "
        "level and one of its strings), dtAppendOrder, dtCommitPlaytime, then dtBumpCell (takes `this`, x, y and the "
        "percent). The Mac's bindings don't know dtBumpBucket and dtBumpCell: they are the calls no other name fits. "
        "If there are none, the compiler put their code inside destroyPlayer: nothing to hook, and the two bytes "
        "above still guard it.",
}


# ---- Files ------------------------------------------------------------------

class Image:
    """One game in a file: its code by offset from where it is loaded (what geode::base::get() returns)."""

    def __init__(self, arch, segs, syms, starts, note=""):
        self.arch, self.segs, self.syms, self.starts, self.note = arch, segs, syms, sorted(set(starts)), note
        self.ptr = 4 if arch == "android32" else 8

    def read(self, at, n):
        for va, data in self.segs:
            if va <= at < va + len(data):
                return data[at - va:at - va + n]
        return b""

    def end_of(self, at, size=0):
        if size:
            return at + size
        i = bisect.bisect_right(self.starts, at)
        return self.starts[i] if i < len(self.starts) else at + 0x4000

    def symbol(self, cls, fn):
        """(offset, size) of a C++ method, whatever its arguments."""
        want = "_ZN%d%s%d%sE" % (len(cls), cls, len(fn), fn)
        hits = {v for k, v in self.syms.items() if k.startswith(want)}
        return hits.pop() if len(hits) == 1 else None


def _macho(d):
    magic, cpu, _, _, ncmds = struct.unpack_from("<IIIII", d, 0)
    if magic != 0xFEEDFACF or cpu not in (0x01000007, 0x0100000C):
        return None
    p, segs, syms, starts, base, note = 32, [], {}, [], None, []
    pending, sections, code = [], 0, set()
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<II", d, p)
        if cmd == 0x19:  # LC_SEGMENT_64
            name = d[p + 8:p + 24].rstrip(b"\0").decode("ascii", "replace")
            va, vs, off, fs = struct.unpack_from("<QQQQ", d, p + 24)
            if name == "__TEXT":
                base = va
            if fs:
                segs.append((va, d[off:off + fs]))
            for i in range(struct.unpack_from("<I", d, p + 64)[0]):
                sections += 1
                if struct.unpack_from("<I", d, p + 72 + 80 * i + 64)[0] & 0x80000000:  # only code in it
                    code.add(sections)
        elif cmd == 0x2:  # LC_SYMTAB
            pending.append(("syms", struct.unpack_from("<IIII", d, p + 8)))
        elif cmd == 0x26:  # LC_FUNCTION_STARTS
            pending.append(("starts", struct.unpack_from("<II", d, p + 8)))
        elif cmd == 0x2C and struct.unpack_from("<I", d, p + 16)[0]:  # LC_ENCRYPTION_INFO_64
            note.append("ENCRYPTED (an App Store file): its code can't be read")
        p += size
    base = base or 0
    for kind, v in pending:
        if kind == "syms":
            symoff, n, stroff, strsize = v
            for i in range(n):
                strx, typ, sect, _, val = struct.unpack_from("<IBBHQ", d, symoff + 16 * i)
                if typ & 0xE0 or (typ & 0x0E) != 0x0E or not strx or sect not in code:
                    continue  # a debug entry, not defined here, or not code
                e = d.find(b"\0", stroff + strx)
                name = d[stroff + strx:e].decode("ascii", "replace")
                syms[name[1:] if name.startswith("_") else name] = (val - base, 0)
        else:
            off, size = v
            at, shift, value = 0, 0, 0
            for b in d[off:off + size]:
                value |= (b & 0x7F) << shift
                if b & 0x80:
                    shift += 7
                    continue
                if value == 0:
                    break
                at += value
                starts.append(at)
                shift = value = 0
    segs = [(va - base, data) for va, data in segs]
    starts += [v[0] for v in syms.values()]
    return Image("imac" if cpu == 0x01000007 else "m1", segs, syms, starts, "; ".join(note))


def _elf(d):
    is64 = d[4] == 2
    machine, = struct.unpack_from("<H", d, 18)
    if machine not in (40, 183) or d[5] != 1:
        return None
    if is64:
        phoff, shoff = struct.unpack_from("<QQ", d, 32)
        phsize, phn, shsize, shn = struct.unpack_from("<HHHH", d, 54)
    else:
        phoff, shoff = struct.unpack_from("<II", d, 28)
        phsize, phn, shsize, shn = struct.unpack_from("<HHHH", d, 42)
    loads = []
    for i in range(phn):
        o = phoff + i * phsize
        if is64:
            typ, _, off, va, _, fs = struct.unpack_from("<IIQQQQ", d, o)
        else:
            typ, off, va, _, fs = struct.unpack_from("<IIIII", d, o)
        if typ == 1:
            loads.append((va, off, fs))
    # Android's base is the first page the library is loaded at.
    base = min(va for va, _, _ in loads) & ~0xFFF
    segs = [(va - base, d[off:off + fs]) for va, off, fs in loads]
    syms = {}
    for i in range(shn):
        o = shoff + i * shsize
        if is64:
            _, typ, _, _, off, size, link = struct.unpack_from("<IIQQQQI", d, o)
        else:
            _, typ, _, _, off, size, link = struct.unpack_from("<IIIIIII", d, o)
        if typ not in (2, 11):  # .symtab, .dynsym
            continue
        so = shoff + link * shsize
        stroff = struct.unpack_from("<Q", d, so + 24)[0] if is64 else struct.unpack_from("<I", d, so + 16)[0]
        for s in range(off, off + size, 24 if is64 else 16):
            if is64:
                name, info, _, shndx, val, sz = struct.unpack_from("<IBBHQQ", d, s)
            else:
                name, val, sz, info, _, shndx = struct.unpack_from("<IIIBBH", d, s)
            if (info & 0xF) != 2 or not shndx or not val:
                continue  # not a function, or not in this file
            e = d.find(b"\0", stroff + name)
            # The low bit only says the code is Thumb.
            syms[d[stroff + name:e].decode("ascii", "replace")] = ((val & ~1 if machine == 40 else val) - base, sz)
    return Image("android64" if machine == 183 else "android32", segs, syms, [v[0] for v in syms.values()])


def _pe(d):
    pe, = struct.unpack_from("<I", d, 0x3C)
    if d[pe:pe + 4] != b"PE\0\0" or struct.unpack_from("<H", d, pe + 4)[0] != 0x8664:
        return None
    n, = struct.unpack_from("<H", d, pe + 6)
    opt, = struct.unpack_from("<H", d, pe + 20)
    segs = []
    for i in range(n):
        _, va, rs, rp = struct.unpack_from("<IIII", d, pe + 24 + opt + 40 * i + 8)
        segs.append((va, d[rp:rp + rs]))
    return Image("win", segs, {}, [v[2] for v in FUNCS.values() if v[2]])


def images(path, data=None):
    """Every game in a file: [(where it was, its bytes, Image)]."""
    if data is None:
        with open(path, "rb") as f:
            data = f.read()
    magic = data[:4]
    if magic == b"PK\3\4":
        out = []
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            for i in z.infolist():
                if i.is_dir() or i.file_size < 4096:
                    continue
                with z.open(i) as f:
                    head = f.read(4)
                if head in (b"\x7fELF", b"\xca\xfe\xba\xbe", b"\xcf\xfa\xed\xfe", b"PK\3\4"):
                    out += [(path + "!" + where, raw, img) for where, raw, img in images(i.filename, z.read(i))]
        return out
    if magic in (b"\xca\xfe\xba\xbe", b"\xca\xfe\xba\xbf"):
        out, wide = [], magic[3] == 0xBF
        for i in range(struct.unpack_from(">I", data, 4)[0]):
            o = 8 + i * (32 if wide else 20)
            off, size = struct.unpack_from(">QQ", data, o + 8) if wide else struct.unpack_from(">II", data, o + 8)
            out += images(path, data[off:off + size])
        return out
    img = (_macho if magic == b"\xcf\xfa\xed\xfe" else _elf if magic == b"\x7fELF" else
           _pe if magic[:2] == b"MZ" else lambda _: None)(data)
    return [(path, data, img)] if img else []


# ---- Following `this` through a function --------------------------------------
#
# A value in a register is ('p', base, off, via) or ('k', number, None, via).
# base: 'this', an argument ('arg1', ...), 'sp', or ('*', base, off): what was
# read from there. via: the instructions that made it, back to `this`: the ones
# an offset is written in, so a check has to cover them too.

class Access:
    def __init__(self, at, base, off, size, kind, fp, value, via, text):
        self.at, self.base, self.off, self.size, self.kind, self.fp = at, base, off, size, kind, fp
        self.value, self.via, self.text = value, via, text

    def covers(self, off):
        return self.off <= off < self.off + self.size


def path(base, off=None):
    s = base if isinstance(base, str) else "[%s]" % path(base[1], base[2])
    return s if off is None else "%s%+#x" % (s, off)


X86 = {}
for _r in "abcd":
    for _n in ("r%sx", "e%sx", "%sx", "%sl", "%sh"):
        X86[_n % _r] = "r%sx" % _r
for _r in ("si", "di", "bp", "sp"):
    for _n in ("r%s", "e%s", "%s", "%sl"):
        X86[_n % _r] = "r%s" % _r
for _r in range(8, 16):
    for _n in ("r%d", "r%dd", "r%dw", "r%db"):
        X86[_n % _r] = "r%d" % _r
A64 = {"fp": "x29", "lr": "x30", "wsp": "sp", "wzr": "xzr"}
A64.update({"w%d" % i: "x%d" % i for i in range(31)})
ARM = {"sb": "r9", "sl": "r10", "fp": "r11", "ip": "r12"}

ABI = {  # this and the arguments, and what a call may change
    "win": (["rcx", "rdx", "r8", "r9"], "rax rcx rdx r8 r9 r10 r11".split()),
    "imac": (["rdi", "rsi", "rdx", "rcx", "r8", "r9"], "rax rcx rdx rsi rdi r8 r9 r10 r11".split()),
    "m1": (["x%d" % i for i in range(8)], ["x%d" % i for i in range(19)] + ["x30"]),
    "android32": (["r0", "r1", "r2", "r3"], ["r0", "r1", "r2", "r3", "r12", "lr"]),
}
ABI["android64"] = ABI["m1"]


class Function:
    def __init__(self, img, start, end, name=""):
        self.img, self.start, self.end, self.name = img, start, end, name
        self.x86 = img.arch in ("win", "imac")
        if self.x86:
            self.md = cs.Cs(cs.CS_ARCH_X86, cs.CS_MODE_64)
        elif img.arch == "android32":
            self.md = cs.Cs(cs.CS_ARCH_ARM, cs.CS_MODE_THUMB)
        else:
            self.md = cs.Cs(cs.CS_ARCH_ARM64, cs.CS_MODE_ARM)
        self.md.detail = True
        self.args, self.clobbered = ABI[img.arch]
        self.code, self.states, self.accesses, self.calls = {}, {}, [], []
        first = {r: ("p", "this" if i == 0 else "arg%d" % i, 0, ()) for i, r in enumerate(self.args)}
        first["rsp" if self.x86 else "sp"] = ("p", "sp", 0, ())
        self.saved = None  # what the function keeps, for code nothing seen jumps to (a switch, a landing pad)
        self._follow([(start, first)])
        self._rest()
        for at in sorted(self.states):
            self._step(at, dict(self.states[at]), collect=True)

    # ---- registers

    def _reg(self, i, r):
        n = i.reg_name(r)
        return (X86 if self.x86 else ARM if self.img.arch == "android32" else A64).get(n, n)

    def _insn(self, at):
        if at not in self.code:
            i = next(self.md.disasm(self.img.read(at, 16), at, 1), None)
            self.code[at] = i if i is None or i.address + i.size <= self.end else None
        return self.code[at]

    # ---- the walk

    def _follow(self, work):
        while work:
            at, state = work.pop()
            old = self.states.get(at)
            if old is not None:
                new = {k: v for k, v in old.items() if k in state and state[k][:3] == v[:3]}
                if len(new) == len(old):
                    continue
                state = new
            if self._insn(at) is None:
                continue
            self.states[at] = state
            for to, s in self._step(at, dict(state)):
                if self.start <= to < self.end:
                    work.append((to, s))

    def _rest(self):
        """Code nothing seen leads to: a switch's cases, exception handling. Followed with what the function keeps."""
        keep = {k: v for k, v in (self.saved or {}).items() if k not in self.clobbered}
        for _ in range(400):
            done = sorted(self.states)
            gap = None
            for a, b in zip(done, done[1:] + ([self.end] if self.img.arch != "win" else [])):
                e = a + self._insn(a).size
                if e < b and any(c not in (0x90, 0xCC, 0x00) for c in self.img.read(e, b - e)):
                    n = self._insn(e)
                    while n is not None and e < b and n.mnemonic.startswith(("nop", "int3", "udf")):
                        e += n.size
                        n = self._insn(e)
                    if e < b and e not in self.states and n is not None:
                        gap = e
                        break
                    self.states.setdefault(e, {}) if n is not None else None
            if gap is None:
                return
            before = len(self.states)
            self._follow([(gap, dict(keep))])
            if len(self.states) == before:
                return

    def _keepers(self, state):
        if self.saved is None:
            self.saved = dict(state)

    # ---- one instruction

    def _step(self, at, s, collect=False):
        i = self._insn(at)
        if i is None:
            return []
        nxt = at + i.size
        fn = self._x86 if self.x86 else self._arm
        before = dict(s)
        goes = fn(i, s, collect)
        cond = self.img.arch == "android32" and i.cc not in (0, cs.arm.ARM_CC_AL) and not i.mnemonic.startswith("it")
        if cond and goes is None:  # an IT block's instruction: it may not have run
            s = {k: v for k, v in s.items() if k in before and before[k][:3] == v[:3]}
        if goes is None:
            return [(nxt, s)]
        return [(t, dict(s)) for t in goes]

    def _access(self, collect, i, base, off, size, kind, fp=False, value=None, via=()):
        if collect and base is not None and not (isinstance(base, str) and base.startswith("sp")):
            self.accesses.append(Access(i.address, base, off, size, kind, fp, value, via,
                                        (i.mnemonic + " " + i.op_str).strip()))

    def _call(self, collect, i, s, target):
        if collect:
            self.calls.append((i.address, target, [s.get(r) for r in self.args[:4]]))
        self._keepers(s)
        for r in self.clobbered:
            s.pop(r, None)

    @staticmethod
    def _add(v, n, at, more=()):
        if v is None or n is None:
            return None
        via = v[3] + more + ((at,) if v[1] != "sp" else ())
        return ("p", v[1], v[2] + n, via) if v[0] == "p" else ("k", v[1] + n, None, via)

    def _sum(self, a, b, at):
        """a + b, one of them a known number."""
        if a is None or b is None:
            return None
        if b[0] == "k":
            return self._add(a, b[1], at, b[3])
        return self._add(b, a[1], at, a[3]) if a[0] == "k" else None

    def _load(self, s, base, off, size, i, via):
        if base is None:
            return None
        if isinstance(base, str) and base.startswith("sp"):
            return s.get(("slot", base, off)) if size == self.img.ptr else None
        return ("p", ("*", base, off), 0, via + (i.address,)) if size >= 4 else None

    @staticmethod
    def _store(s, base, off, size, v):
        if isinstance(base, str) and base.startswith("sp"):
            for k in [k for k in s if isinstance(k, tuple) and k[1] == base and off - 8 < k[2] < off + size]:
                del s[k]
            if v is not None:
                s[("slot", base, off)] = v

    # ---- x86-64 (Intel Macs, and Windows)

    def _x86(self, i, s, collect):
        m, ops, X = i.mnemonic, i.operands, cs.x86
        at = i.address

        def place(o):
            b = self._reg(i, o.mem.base) if o.mem.base else None
            x = self._reg(i, o.mem.index) if o.mem.index else None
            if b == "rip":
                return None, 0, ()
            v = s.get(b) if b else ("k", 0, None, ())
            if x:
                k = s.get(x)
                k = ("k", k[1] * o.mem.scale, None, k[3]) if k and k[0] == "k" else k if o.mem.scale == 1 else None
                v = self._sum(v, k, at) if v and k else None
            if v is None or v[0] != "p":
                return None, 0, ()
            via = tuple(a for a in v[3] if a != at)
            return v[1], v[2] + o.mem.disp, via

        if m == "call":
            t = ops[0]
            self._call(collect, i, s, t.imm if t.type == X.X86_OP_IMM else None)
            return None
        if m in ("ret", "ud2", "int3", "hlt"):
            return []
        if m == "jmp":
            if ops[0].type != X.X86_OP_IMM:
                self._keepers(s)
                return []
            if not self.start <= ops[0].imm < self.end:
                self._call(collect, i, s, ops[0].imm)
                return []
            return [ops[0].imm]
        if m.startswith("j"):
            self._keepers(s)
            return [ops[0].imm, at + i.size]
        if m == "push":
            v = s.get(self._reg(i, ops[0].reg)) if ops[0].type == X.X86_OP_REG else None
            sp = self._add(s.get("rsp"), -8, at)
            self._set(s, "rsp", sp)
            if sp:
                self._store(s, sp[1], sp[2], 8, v)
            return None
        if m == "pop":
            sp = s.get("rsp")
            v = self._load(s, sp[1], sp[2], 8, i, ()) if sp else None
            self._set(s, "rsp", self._add(sp, 8, at))
            self._set(s, self._reg(i, ops[0].reg), v)
            return None
        # Memory first: the values the addresses are made of are the ones before this instruction.
        got = None
        fp = m.endswith(("ss", "sd", "ps", "pd")) and m not in ("movsd",) or m in ("movsd",) and len(ops) == 2 and any(
            o.type == X.X86_OP_REG and i.reg_name(o.reg).startswith("xmm") for o in ops)
        for n, o in enumerate(ops):
            if o.type != X.X86_OP_MEM or m == "lea" or m.startswith("nop"):
                continue
            base, off, via = place(o)
            w, r = bool(o.access & cs.CS_AC_WRITE), bool(o.access & cs.CS_AC_READ)
            if m == "cmp" or m == "test":
                w, r = False, True
            src = ops[1] if len(ops) > 1 else None
            v = None
            if w and src is not None and src.type == X.X86_OP_IMM:
                v = ("k", src.imm, None, ())
            elif w and src is not None and src.type == X.X86_OP_REG:
                v = s.get(self._reg(i, src.reg))
            kind = ("r" if r else "") + ("w" if w else "")
            if m == "inc" or (m == "add" and v == ("k", 1, None, ())):
                kind = "+1"
            self._access(collect, i, base, off, o.size, kind, fp, v, via)
            if w:
                self._store(s, base, off, o.size, v if m == "mov" else None)
            elif base is not None:
                got = self._load(s, base, off, o.size, i, via)
        # Then what it leaves in a register.
        dst = self._reg(i, ops[0].reg) if ops and ops[0].type == X.X86_OP_REG else None
        old = dict(s)
        for r in i.regs_access()[1]:
            r = self._reg(i, r)
            if r != "rsp" or m not in ("sub", "add"):
                s.pop(r, None)
        if dst is None or m in ("cmp", "test"):
            return None
        o1 = ops[1] if len(ops) > 1 else None
        v = None
        if m in ("mov", "movabs", "movzx", "movsxd", "movsx"):
            if o1.type == X.X86_OP_REG:
                v = old.get(self._reg(i, o1.reg)) if o1.size >= 4 else None
            elif o1.type == X.X86_OP_IMM:
                v = ("k", o1.imm, None, (at,))
            else:
                v = got
        elif m == "lea":
            base, off, via = place(o1) if o1.mem.base else (None, 0, ())
            v = ("p", base, off, via + (() if base == "sp" else (at,))) if base is not None else None
        elif m == "xor" and o1.type == X.X86_OP_REG and o1.reg == ops[0].reg:
            v = ("k", 0, None, ())
        elif m in ("add", "sub") and o1.type == X.X86_OP_IMM:
            v = self._add(old.get(dst), o1.imm if m == "add" else -o1.imm, at)
        elif m == "inc":
            v = self._add(old.get(dst), 1, at)
        elif m == "and" and dst == "rsp":
            v = ("p", "sp@%x" % at, 0, ())
        self._set(s, dst, v)
        return None

    @staticmethod
    def _set(s, r, v):
        if v is None:
            s.pop(r, None)
        else:
            s[r] = v

    # ---- arm64 (Apple silicon, 64-bit Android) and Thumb (32-bit Android)

    def _arm(self, i, s, collect):
        A = cs.arm if self.img.arch == "android32" else cs.arm64
        thumb = self.img.arch == "android32"
        REG, IMM, MEM = cs.CS_OP_REG, cs.CS_OP_IMM, cs.CS_OP_MEM
        m, ops, at = i.mnemonic.split(".")[0] if thumb else i.mnemonic, i.operands, i.address
        nxt = at + i.size
        cond = thumb and i.cc not in (0, A.ARM_CC_AL)
        if thumb and cond and not m.startswith("it"):  # moveq -> mov
            cc = {1: "eq", 2: "ne", 3: "hs", 4: "lo", 5: "mi", 6: "pl", 7: "vs", 8: "vc", 9: "hi", 10: "ls",
                  11: "ge", 12: "lt", 13: "gt", 14: "le"}.get(i.cc, "")
            if cc and m.endswith(cc):
                m = m[:-2]

        def val(o):
            if o.type == REG:
                r = self._reg(i, o.reg)
                v = ("k", 0, None, ()) if r == "xzr" else s.get(r)
            elif o.type == IMM:
                v = ("k", o.imm, None, ())
            else:
                return None
            if o.shift.type and v is not None:
                if v[0] == "k" and o.shift.type in (A.ARM_SFT_LSL if thumb else A.ARM64_SFT_LSL,):
                    return ("k", v[1] << o.shift.value, None, v[3])
                return None
            return v

        def place(o):
            b = self._reg(i, o.mem.base)
            if b == "pc":
                return "pc", ((at + 4) & ~3) + o.mem.disp, ()
            v = s.get(b)
            if o.mem.index:
                k = s.get(self._reg(i, o.mem.index))
                if k and k[0] == "k" and o.shift.type:
                    k = ("k", k[1] << o.shift.value, None, k[3])
                elif o.shift.type:
                    k = None
                v = self._sum(v, k, at)
            if v is None or v[0] != "p":
                return None, 0, ()
            return v[1], v[2] + o.mem.disp, tuple(a for a in v[3] if a != at)

        # ---- branches and calls
        if m in ("bl", "blx") or (not thumb and m.startswith("bl") and m not in ("bl",) and "r" in m):
            self._call(collect, i, s, ops[0].imm if ops[0].type == IMM else None)
            return None
        if m in ("ret", "retab", "retaa", "brk", "udf", "trap") or (thumb and m == "bx"):
            if thumb and m == "bx" and self._reg(i, ops[0].reg) != "lr":
                self._keepers(s)
            return [nxt] if cond else []
        if m in ("br", "tbb", "tbh", "braa", "brab"):
            self._keepers(s)
            return []
        if m in ("b", "b.w") or (not thumb and m.startswith("b.")):
            self._keepers(s)
            t = ops[0].imm
            maybe = cond or m.startswith("b.") and not thumb
            if not self.start <= t < self.end:
                if not maybe:
                    self._call(collect, i, s, t)
                return [nxt] if maybe else []
            return [t, nxt] if maybe else [t]
        if m in ("cbz", "cbnz", "tbz", "tbnz"):
            self._keepers(s)
            return [ops[-1].imm, nxt]
        # ---- the stack's own instructions
        if thumb and m in ("push", "vpush"):
            sp = s.get("sp")
            width = 4 if m == "push" else 8
            if sp:
                sp = self._add(sp, -width * len(ops), at)
                self._set(s, "sp", sp)
                for n, o in enumerate(ops):
                    self._store(s, sp[1], sp[2] + width * n, width, s.get(self._reg(i, o.reg)) if width == 4 else None)
            return None
        if thumb and m in ("pop", "vpop"):
            sp, width, out = s.get("sp"), 4 if m == "pop" else 8, False
            for n, o in enumerate(ops):
                r = self._reg(i, o.reg)
                out = out or r == "pc"
                self._set(s, r, self._load(s, sp[1], sp[2] + width * n, width, i, ()) if sp and width == 4 else None)
            self._set(s, "sp", self._add(sp, width * len(ops), at))
            return ([nxt] if cond else []) if out else None
        # ---- memory
        mems = [o for o in ops if o.type == MEM]
        if mems and m[:2] in ("ld", "st", "vl", "vs"):
            o = mems[0]
            base, off, via = place(o)
            store = m.startswith(("st", "vst"))
            regs = [x for x in ops[:ops.index(o)] if x.type == REG]
            if m.startswith(("stxr", "stlxr")):
                regs = regs[1:]
            names = [i.reg_name(x.reg) for x in regs]
            fp = bool(names) and names[0][0] in "sdqvhb" and names[0] not in ("sp", "sb", "sl")
            each = {"b": 1, "h": 2, "s": 4, "d": 8, "q": 16}.get(names[0][0], 4) if fp else \
                4 if thumb or (names and names[0].startswith("w")) else 8
            if not fp:
                tail = m[3:] if m[:3] in ("ldr", "str") else m[4:] if m[:4] in ("ldur", "stur", "ldtr", "sttr") else \
                    m[-1:] if m.startswith(("ldar", "stlr", "ldap", "ldax", "ldxr")) and m[-1] in "bh" else ""
                each = {"b": 1, "sb": 1, "h": 2, "sh": 2, "sw": 4}.get(tail, each)
            post = ops[-1].imm if ops[-1].type == IMM and ops[-1] is not o else None
            new = {}
            for n, x in enumerate(regs):
                r = self._reg(i, x.reg)
                if store:
                    v = ("k", 0, None, ()) if r == "xzr" else None if fp else s.get(r)
                    inc = v is not None and v[0] == "p" and base is not None and v[1] == ("*", base, off + n * each) \
                        and v[2] == 1
                    self._access(collect, i, base, off + n * each, each, "+1" if inc else "w", fp, v,
                                 via + (tuple(a for a in v[3] if a not in via and a != at) if inc else ()))
                    if base is not None:
                        self._store(s, base, off + n * each, each, v)
                else:
                    self._access(collect, i, base if base != "pc" else None, off + n * each, each, "r", fp, None, via)
                    if base == "pc":
                        raw = self.img.read(off, 4)
                        v = ("k", struct.unpack("<I", raw)[0], None, (at,)) if thumb and len(raw) == 4 else None
                    else:
                        v = self._load(s, base, off + n * each, each, i, via) if not fp else None
                    new[r] = v
            for r in i.regs_access()[1]:
                r = self._reg(i, r)
                if r not in new and not (i.writeback and o.mem.base and r == self._reg(i, o.mem.base)):
                    s.pop(r, None)
            if i.writeback and o.mem.base:
                b = self._reg(i, o.mem.base)
                self._set(s, b, self._add(s.get(b), post if post is not None else o.mem.disp, at))
            for r, v in new.items():
                self._set(s, r, v)
            return None
        # ---- values
        dst = self._reg(i, ops[0].reg) if ops and ops[0].type == REG else None
        v, known = None, True
        if m in ("mov", "movs", "movw", "movz", "mov.w") and len(ops) == 2:
            v = val(ops[1])
            if v is not None and v[0] == "k" and ops[1].type == IMM:
                v = ("k", v[1], None, (at,))
        elif m == "movk":
            old, sh = s.get(dst), ops[1].shift.value
            if old and old[0] == "k":
                v = ("k", old[1] & ~(0xFFFF << sh) | ops[1].imm << sh, None, old[3] + (at,))
        elif m == "movt":
            old = s.get(dst)
            if old and old[0] == "k":
                v = ("k", old[1] & 0xFFFF | ops[1].imm << 16, None, old[3] + (at,))
        elif m in ("add", "adds", "addw", "sub", "subs", "subw") and dst:
            a, b = (val(ops[0]), val(ops[1])) if len(ops) == 2 else (val(ops[1]), val(ops[2]))
            if m.startswith("sub"):
                b = ("k", -b[1], None, b[3]) if b and b[0] == "k" else None
            v = self._sum(a, b, at)
        elif m in ("and", "bic", "bfc") and dst == "sp":
            v = ("p", "sp@%x" % at, 0, ())
        else:
            known = False
        for r in i.regs_access()[1]:
            s.pop(self._reg(i, r), None)
        if known and dst:
            self._set(s, dst, v)
        return None


# ---- RULES: each number from what GD's code does with it ----------------------

class Found:
    def __init__(self):
        self.offsets, self.sites, self.unsure, self.funcs, self.notes = {}, {}, {}, {}, []

    def one(self, name, choices, why):
        choices = sorted(set(choices))
        if len(choices) == 1:
            self.offsets[name] = choices[0]
            return choices[0]
        self.unsure[name] = (choices, why)
        return None


# A hook (GucciBot's or another mod's) writes its jump over a function's first
# bytes, so a check there would fail in a game that is fine.
HOOKED = 24


def sites(fn, accesses):
    """The bytes a check has to cover: each access with the instructions its offset is written in, but for the ones
    in a hook's way: ([(offset, bytes, [(where, instruction), ...])], [(where, instruction) left out])."""
    want, out, left = set(), [], []
    for a in accesses:
        want.update(a.via)
        want.add(a.at)
    for at in sorted(want):
        i = fn._insn(at)
        text = (at, (i.mnemonic + " " + i.op_str).strip())
        if at < fn.start + HOOKED:
            left.append(text)
        elif out and at - out[-1][1] <= 12:
            out[-1][1] = at + i.size
            out[-1][2].append(text)
        else:
            out.append([at, at + i.size, [text]])
    return [(a, fn.img.read(a, b - a), t) for a, b, t in out], left


def pick(f, fn, found):
    """The first of these accesses whose bytes no hook at the function's start writes over. On ARM the first
    instructions often make the part of the offset that is too big for one: then the access alone has to do. The
    whole offset was read from the file, and the build compares it with the bindings; the check is there to show
    that the game running is that file."""
    found = list(found)
    for clear in (lambda a: min(a.via + (a.at,)), lambda a: a.at):
        for a in found:
            if clear(a) >= fn.start + HOOKED:
                return a
    f.notes.append("%s at %#x is written over by a hook on %s: look for another place that uses it" % (
        path(found[0].base, found[0].off), found[0].at, fn.name))
    return found[0]


def solve(img, addr):
    """addr: name -> (offset, end)."""
    f = Found()
    F = {n: Function(img, a, e, n) for n, (a, e) in addr.items() if n in LOOK}
    f.funcs = F
    P = img.ptr

    def of(name, **want):
        return [a for a in (F[name].accesses if name in F else [])
                if all(getattr(a, k) == v for k, v in want.items())]

    # updateTestModeLabel: two bytes side by side, another byte, a float.
    L = "PlayLayer::updateTestModeLabel"
    bytes_ = [a for a in of(L, base="this") if not a.fp and a.size <= 2 and "r" in a.kind]
    offs = {o for a in bytes_ for o in range(a.off, a.off + a.size)}
    pair = f.one("plIgnoreDamageUsed", [o for o in offs if o + 1 in offs and o - 1 not in offs and o + 2 not in offs],
                 "two bytes side by side in updateTestModeLabel")
    if pair is not None:
        f.offsets["plSpeedChanged"] = pair + 1
        f.sites["kCheckFlags"] = (F[L], [pick(f, F[L], (a for a in bytes_ if a.covers(o))) for o in (pair, pair + 1)])
    others = [a for a in bytes_ if pair is None or not (a.covers(pair) or a.covers(pair + 1))]
    speed = f.one("gblSpeed", [a.off for a in of(L, base="this", size=4, fp=True) if a.kind == "r"],
                  "the float updateTestModeLabel compares with 1")
    if speed is not None:
        f.sites["kCheckSpeed"] = (F[L], [pick(f, F[L], (a for a in of(L, base="this", size=4, fp=True)
                                                        if a.off == speed))])

    # timeSliderChanged: the speed, and the music's 4 bytes on, through a pointer in `this`.
    T = "TimeSpeedControl::timeSliderChanged"
    writes = [a for a in of(T, size=4) if a.kind == "w" and isinstance(a.base, tuple) and a.base[1] == "this"]
    pairs = {(a.base, a.off) for a in writes if any(b.base == a.base and b.off == a.off + 4 for b in writes)}
    music = f.one("gblMusicSpeed", [o + 4 for _, o in pairs], "two floats side by side written by timeSliderChanged")
    if music is not None:
        f.sites["kCheckMusicSpeed"] = (F[T], [pick(f, F[T], (a for a in writes if a.off == music))])
        if speed is not None and speed + 4 != music:
            f.notes.append("GD's speed: updateTestModeLabel reads %#x, timeSliderChanged writes %#x" % (speed, music - 4))

    # resetLevel: the same byte written in both players, and the layer's own switch right by it.
    R = "PlayLayer::resetLevel"
    bw = [a for a in of(R, size=1) if a.kind == "w"]
    inp = [a for a in bw if isinstance(a.base, tuple) and a.base[1] == "this"]
    both = {(a.base[2], a.off) for a in inp if any(b.base == ("*", "this", a.base[2] + P) and b.off == a.off for b in inp)}
    if len(both) == 1:
        p1, pd = both.pop()
        f.offsets.update(gblPlayer1=p1, gblPlayer2=p1 + P, playerIgnoreDamage=pd)
        w1 = next(a for a in inp if a.base[2] == p1 and a.off == pd)
        w2 = next(a for a in inp if a.base[2] == p1 + P and a.off == pd)
        near = [a for a in bw if a.base == "this" and abs(a.at - w1.at) < 0x60 and a.off in {b.off for b in others}]
        own = f.one("gblIgnoreDamage", [a.off for a in near],
                    "the byte resetLevel clears beside the players', which updateTestModeLabel reads too")
        used = [a for a in of(R, base="this", size=1) if a.off == pair and abs(a.at - w1.at) < 0x60]
        if own is not None and used:
            f.sites["kCheckIgnoreDamageOff"] = (F[R], [pick(f, F[R], used),
                                                       pick(f, F[R], (a for a in near if a.off == own)), w1, w2])
    else:
        f.unsure["playerIgnoreDamage"] = (sorted(both), "one byte written in both players by resetLevel")
    own = f.offsets.get("gblIgnoreDamage")
    f.one("gblTestMode", [a.off for a in others if a.off != own], "updateTestModeLabel's other byte")
    adds = [a for a in of(R, size=4) if a.kind == "+1" and isinstance(a.base, tuple) and a.base[1] == "this"]
    n = f.one("levelPracticeAttempts", [a.off for a in adds], "the number resetLevel adds 1 to in the level")
    if n is not None:
        f.offsets["gblLevel"] = adds[0].base[2]
        f.sites["kCheckPracticeAttempts"] = (F[R], [pick(f, F[R], adds)])

    # writePersistentSave: the pointer in `this` it writes one field after another into.
    S = "PlayLayer::writePersistentSave"
    into = {}
    for a in of(S):
        if a.kind == "w" and isinstance(a.base, tuple) and a.base[1] == "this":
            into.setdefault(a.base[2], set()).add(a.off)
    cp = f.one("plSaveCheckpoint", [o for o, w in into.items() if len(w) >= 4], "what writePersistentSave writes into")
    if cp is not None:
        f.sites["kCheckSaveCheckpoint"] = (F[S], [pick(f, F[S], (a for a in of(S, base="this")
                                                                 if a.off == cp and a.kind == "r"))])
    return f


def callers(img, target):
    """How many places in the file call it directly."""
    n = 0
    for va, data in img.segs:
        if img.arch in ("m1", "android64"):
            for i, w in enumerate(array.array("I", data[:len(data) & ~3])):
                if w & 0x7C000000 == 0x14000000:
                    n += va + 4 * i + ((w & 0x3FFFFFF ^ 0x2000000) - 0x2000000) * 4 == target
        elif img.arch != "android32":
            for m in re.finditer(rb"[\xe8\xe9]", data[:-4]):
                n += va + m.end() + 4 + struct.unpack_from("<i", data, m.end())[0] == target
    return n


def missing_functions(img, addr, f):
    """dtBumpBucket and dtBumpCell, the two the Mac's bindings don't have, from destroyPlayer's calls:
    ({row name: its address, or None: destroyPlayer doesn't call it}, the calls, notes)."""
    # GD's Windows code has one call to each. Something called from all over is a helper (a string's append), so
    # the compiler put the function's own code inside destroyPlayer.
    names = {a: n for n, (a, _) in addr.items()}
    D = f.funcs.get("PlayLayer::destroyPlayer")
    out, rows, notes = {}, [], []
    if not D:
        return out, rows, notes
    calls = sorted(D.calls, key=lambda c: c[0])
    level = ("p", ("*", "this", f.offsets.get("gblLevel")))
    for at, to, args in calls:
        rows.append((at, to, names.get(to, ""), [
            "-" if v is None else "%#x" % v[1] if v[0] == "k" else path(v[1], v[2]) for v in args]))
    order = [n for n, c in enumerate(calls) if names.get(c[1]) == "GJGameLevel::dtAppendOrder"]
    commit = [n for n, c in enumerate(calls) if names.get(c[1]) == "PlayLayer::dtCommitPlaytime"]
    if order:
        # The bucket is counted right before the order is written.
        out["kDtBumpBucket"] = None
        if order[0]:
            at, to, args = calls[order[0] - 1]
            if to is not None and to not in names and calls[order[0]][0] - at < 0x60 and callers(img, to) <= 2:
                if args[1] and args[1][:2] == level and args[1][2]:
                    out["kDtBumpBucket"] = to
                elif args[0] and args[0][:2] == level and args[0][2]:
                    notes.append("%#x looks like dtBumpBucket, but it is handed the string first, not the level: its "
                                 "arguments aren't the bindings', so it can't be hooked as they have it" % to)
                    out["kDtBumpBucket"] = 0
    if commit:
        # The next thing the layer itself is asked to do.
        out["kDtBumpCell"] = None
        for at, to, args in calls[commit[0] + 1:]:
            if at - calls[commit[0]][0] > 0x140:
                break
            if to is not None and to not in names and args[0] and args[0][:3] == ("p", "this", 0):
                out["kDtBumpCell"] = to if callers(img, to) <= 2 else None
                break
    return out, rows, notes


# ---- Output -------------------------------------------------------------------

GAMES = {
    "imac": "the Mac game, Intel",
    "m1": "the Mac game, Apple silicon",
    "android64": "Android, 64-bit (lib/arm64-v8a/libcocos2dcpp.so)",
    "android32": "Android, 32-bit (lib/armeabi-v7a/libcocos2dcpp.so)",
    "win": "Windows (its numbers are in core/gd_addresses.hpp; this only shows what the rules find)",
}
CHECKS = [
    ("kCheckFlags", "PlayLayer no-progress flags"),
    ("kCheckSpeed", "GD speed"),
    ("kCheckMusicSpeed", "GD music speed"),
    ("kCheckIgnoreDamageOff", "Ignore Damage fields"),
    ("kCheckPracticeAttempts", "GJGameLevel practice attempts"),
    ("kCheckSaveCheckpoint", "PlayLayer platformer save checkpoint"),
]


def wrap(text, width, first, more):
    out, line = [], first
    for w in text.split():
        if len(line) + len(w) + 1 > width and line.strip():
            out.append(line)
            line = more
        line += ("" if not line.strip() or line.endswith("{") else " ") + w
    return "\n".join(out + [line])


def place(offset, b, pad):
    """{offset, {bytes}} over as many lines as it takes."""
    return wrap("{%#x, {%s}}" % (offset, ", ".join("0x%02x" % x for x in b)), 112, pad, pad + "  ")


def block(img, where, raw, f, gone):
    pad = " " * 4
    out = [pad + "// ==== %s: %s." % (img.arch, GAMES[img.arch]),
           pad + "// Read from its %s (sha256 %s...) with tools/gd_sites.py." % (
               os.path.basename(where.split("!")[-1]), hashlib.sha256(raw).hexdigest()[:12])]
    out.append(pad + "inline constexpr FileOffsets kFile{")
    for n, _ in FIELDS:
        if n in f.offsets:
            out.append(pad + "    .%s = %#x," % (n, f.offsets[n]))
    out.append(pad + "};")
    for k, name in CHECKS:
        if k not in f.sites:
            out.append(pad + "// %s: NOT FOUND, read its function with --look" % k)
            out.append(pad + 'inline constexpr GuardedCheck %s{"%s", {}};' % (k, name))
            continue
        fn, acc = f.sites[k]
        rows, left = sites(fn, acc)
        out.append(pad + "// %s" % fn.name)
        for t in left:
            out.append(pad + "//   (%#x: %s: where a hook writes, so not checked)" % t)
        for _, _, text in rows:
            out += [pad + "//   %#x: %s" % t for t in text]
        out.append(pad + "inline constexpr GuardedCheck %s{" % k)
        out.append(pad + '    "%s",' % name)
        out.append(pad + "    {")
        out += [place(a, b, pad + "        ") + "," for a, b, _ in rows]
        out.append(pad + "    }};")
    for k, name in (("kDtBumpCell", "PlayLayer::dtBumpCell"), ("kDtBumpBucket", "GJGameLevel::dtBumpBucket")):
        if img.arch not in ("imac", "m1", "win"):
            break  # Android names them
        a = gone.get(k, 0)
        if a:
            fn, b, at = Function(img, a, img.end_of(a)), b"", a
            while len(b) < 20 and fn._insn(at) is not None:
                b, at = b + img.read(at, fn._insn(at).size), at + fn._insn(at).size
            out.append(pad + "inline constexpr GuardedSite %s{" % k)
            out.append(wrap("%#x, {%s}," % (a, ", ".join("0x%02x" % x for x in b)), 112, pad + "    ", pad + "     "))
            out.append(pad + '    "%s"};' % name)
        elif a is None:
            out.append(pad + "// destroyPlayer calls nothing that fits: its code is inside destroyPlayer (check by eye).")
            out.append(pad + 'inline constexpr GuardedSite %s{kNoSuchFunction, {}, "%s"};' % (k, name))
        else:
            out.append(pad + "// %s: NOT FOUND, read destroyPlayer with --look" % k)
            out.append(pad + 'inline constexpr GuardedSite %s{0, {}, "%s"};' % (k, name))
    return "\n".join(out)


def bro_addresses(path_, arch):
    """name -> address, from a bindings file."""
    key = {"imac": "imac", "m1": "m1", "win": "win"}.get(arch)
    out, cls = {}, None
    with open(path_, encoding="utf-8") as fh:
        for line in fh:
            m = re.match(r"class ([\w:]+)", line)
            if m:
                cls = m[1]
                continue
            m = re.search(r"([~\w]+)\s*\(.*\)[^=]*=(.*)", line)
            a = m and re.search(r"\b%s (0x[0-9a-fA-F]+)" % key, m[2])
            if cls and a:
                out.setdefault("%s::%s" % (cls, m[1]), int(a[1], 16))
    return out


def addresses(img, bro):
    """name -> (offset, end) for this game, and what couldn't be found."""
    out, lost = {}, []
    known = bro_addresses(bro, img.arch) if bro and img.arch in ("imac", "m1", "win") else {}
    if known:
        img.starts = sorted(set(img.starts) | set(known.values()))
    for name, at in FUNCS.items():
        cls, fn = name.split("::")
        sym = img.symbol(cls, fn)
        if sym:
            out[name] = (sym[0], img.end_of(sym[0], sym[1]))
            continue
        a = known.get(name)
        if a is None and img.arch in ("imac", "m1", "win"):
            a = at[("imac", "m1", "win").index(img.arch)]
        if not a:
            lost.append(name)
            continue
        out[name] = (a, img.end_of(a))
    return out, lost


def report(where, raw, img, args):
    print("=" * 100)
    print("%s: %s%s" % (img.arch, where, "  " + img.note if img.note else ""))
    if img.note:
        return False
    addr, lost = addresses(img, args.bro)
    ok = True
    for n, (a, e) in addr.items():
        start = "" if a in img.starts or img.arch == "win" else \
            "   NOT THE START OF A FUNCTION in this file: another GD version?"
        ok = ok and not start
        print("  %-38s %#9x  %5d bytes%s" % (n, a, e - a, start))
    for n in lost:
        ok = ok and img.arch == "win"
        print("  %-38s not in this file" % n)
    f = solve(img, addr)
    gone, calls, more = missing_functions(img, addr, f)
    told = dict(x.split("=") for x in args.bindings.split(",")) if args.bindings else {}
    print("\n  What GD's code uses:")
    for n, bound in FIELDS:
        if n in f.offsets:
            line = "%#x" % f.offsets[n]
            if n in told:
                same = int(told[n], 16) == f.offsets[n]
                ok = ok and same
                line += "   the bindings agree" if same else "   THE BINDINGS SAY %s" % told[n]
        else:
            ok = False
            c, why = f.unsure.get(n, ([], "found with another one that is missing"))
            line = "? %s   (%s)" % (", ".join("%#x" % x if isinstance(x, int) else str(x) for x in c) or "nothing", why)
        print("    %-22s %-12s %s" % (n, line, "" if n in told else bound))
    for n in f.notes + more:
        ok = False
        print("  NOTE: " + n)
    if img.arch in ("imac", "m1"):  # the two the Mac's bindings don't have (0: not found; None: inside destroyPlayer)
        ok = ok and all(gone.get(k, 0) != 0 for k in ("kDtBumpCell", "kDtBumpBucket"))
    if args.look:
        for name, fn in f.funcs.items():
            print("\n---- %s (%#x)" % (name, fn.start))
            print(wrap(LOOK[name], 110, "     ", "     "))
            for a in sorted(fn.accesses, key=lambda a: a.at):
                if path(a.base).count("[") > 1 or not path(a.base).strip("[").startswith("this"):
                    continue
                made = "" if not a.via else "   with " + ", ".join("%#x" % v for v in a.via)
                print("     %#9x %-3s %d%s %-28s %-24s %s%s" % (
                    a.at, a.kind, a.size, "f" if a.fp else " ", path(a.base, a.off),
                    img.read(a.at, fn._insn(a.at).size).hex(), a.text, made))
            if name == "PlayLayer::destroyPlayer":
                print("     its calls (the address, what it calls, what it hands over):")
                for at, to, called, a in calls:
                    print("     %#9x %-10s %-32s %s" % (at, "%#x" % to if to is not None else "?", called or "?",
                                                         "  ".join(a)))
    text = block(img, where, raw, f, gone)
    print("\n  For src/core/gd_safety_sites.hpp, the %s block:\n" % img.arch)
    print(text)
    print()
    if args.write:
        if not ok:
            print("  NOT WRITTEN: something above is missing or doesn't agree.")
        else:
            write_block(args.write, img.arch, text)
            print("  Written to %s." % args.write)
    return ok


def write_block(header, arch, text):
    """The block over the one that is there: from its "// ==== imac:" line to the next #elif or #endif."""
    with open(header, encoding="utf-8", newline="") as fh:
        s = fh.read()
    nl = "\r\n" if "\r\n" in s else "\n"
    s, n = re.subn(r"(?ms)^    // ==== %s: .*?(?=^#e(?:lif|ndif))" % arch, lambda _: text + "\n", s.replace("\r\n", "\n"))
    if n != 1:
        sys.exit("%s has %d places for %s's block" % (header, n, arch))
    with open(header, "w", encoding="utf-8", newline="") as fh:
        fh.write(s.replace("\n", nl))


def listing(img, start, end, name):
    fn = Function(img, start, end, name)
    by = {}
    for a in fn.accesses:
        by.setdefault(a.at, []).append("%s %s" % (a.kind, path(a.base, a.off)))
    at = start
    while at < end:
        i = fn._insn(at)
        if i is None:
            print("%#9x: %s" % (at, img.read(at, 4).hex()))
            at += 1 if fn.x86 else 2 if img.arch == "android32" else 4
            continue
        print("%#9x: %-24s %-52s %s" % (at, i.bytes.hex(), i.mnemonic + " " + i.op_str, "; ".join(by.get(at, []))))
        at += i.size


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("file")
    p.add_argument("--slice")
    p.add_argument("--look", action="store_true")
    p.add_argument("--func")
    p.add_argument("--at")
    p.add_argument("--len", default="0x40")
    p.add_argument("--write")
    p.add_argument("--bro")
    p.add_argument("--bindings")
    args = p.parse_args()
    found = [x for x in images(args.file) if not args.slice or x[2].arch == args.slice]
    if not found:
        print("no Mac, Android or Windows game in %s%s" % (args.file, " for " + args.slice if args.slice else ""))
        return 2
    ok = True
    for where, raw, img in found:
        if args.at:
            a = int(args.at, 16)
            print("%s: %s" % (img.arch, where))
            listing(img, a, a + int(args.len, 16), "")
        elif args.func:
            addr, _ = addresses(img, args.bro)
            cls, fn = args.func.split("::")
            sym = img.symbol(cls, fn)
            at = (sym[0], img.end_of(*sym)) if sym else addr.get(args.func)
            if not at and args.bro:
                a = bro_addresses(args.bro, img.arch).get(args.func)
                at = (a, img.end_of(a)) if a else None
            print("%s: %s %s" % (img.arch, where, args.func if at else args.func + " isn't here"))
            if at:
                listing(img, at[0], at[1], args.func)
        else:
            ok = report(where, raw, img, args) and ok
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
