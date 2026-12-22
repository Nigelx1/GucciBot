"""Writes resources/THIRD_PARTY_LICENSES.txt: the notices of everything compiled into the mod or shipped with it.

    python tools/make_licenses.py [build folder, default build]

The libraries' texts come from the build's own copies (build/_deps), so run it after a build when a library is added or
updated. The rest is below. THIRD_PARTY.md is the short list of the same things, for people."""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEPS = os.path.join(ROOT, sys.argv[1] if len(sys.argv) > 1 else "build", "_deps")
SDK = os.environ.get("GEODE_SDK", r"C:\GeodeSDK")

MIT = """Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE."""


def read(*parts):
    with open(os.path.join(*parts), encoding="utf-8", errors="replace") as f:
        return f.read().strip()


def dep(name, file="LICENSE"):
    return read(DEPS, name + "-src", file)


def mit(*holders):
    return "\n".join(["MIT License", ""] + ["Copyright (c) " + h for h in holders] + ["", MIT])


ENTRIES = [
    ("Silicate, by peony, and work built on it by anticroom and Absent", "https://git.puppy.lgbt/silicate/silicate",
     "GNU General Public License, version 3: the text is in the file LICENSE, next to this one.\n"
     "GucciBot's engine is a port of Silicate. Calculate, sub-tick recording and the intro card are anticroom's, and the\n"
     "Pathfinder's default engine is Absent's. That is why GucciBot is under the same license."),
    ("FFmpeg n8.0.1-64-g15504610b0, with x264 and the other libraries built into it (Windows and Mac)", "https://ffmpeg.org",
     "GNU General Public License, version 3 or later: the text is in the file LICENSE, next to this one.\n"
     "The files, how they were built, and their source: https://github.com/Nigelx1/guccibot-build-files"),
    ("Frame Window Counter, by C0nscious (hyper-5): the code of the L* score", "https://github.com/hyper-5/frame-window-counter",
     mit("2026 hyper-5")),
    ("tcm-rs, by tcbot.pro: the layout the .tcm reader follows", "https://github.com/tcbot-gd/tcm-rs", mit("2025 tcbot.pro")),
    ("Dear ImGui", "https://github.com/ocornut/imgui", dep("imgui", "LICENSE.txt")),
    ("stb_rect_pack, stb_textedit, stb_truetype (inside Dear ImGui)", "https://github.com/nothings/stb", mit("2017 Sean Barrett")),
    ("ProggyClean, a font inside Dear ImGui", "http://www.proggyfonts.net", mit("2004, 2005 Tristan Grimmer")),
    ("gd-imgui-cocos", "https://github.com/matcool/gd-imgui-cocos", dep("gd-imgui-cocos")),
    ("SafetyHook (Windows)", "https://github.com/cursey/safetyhook", dep("safetyhook")),
    ("Zydis (Windows)", "https://github.com/zyantific/zydis", dep("zydis")),
    ("Zycore (Windows)", "https://github.com/zyantific/zycore-c", mit("2018-2024 Florian Bernd", "2018-2024 Joel Höner")),
    ("zlib", "https://zlib.net", dep("zlib")),
    ("Geode SDK, TulipHook, matjson, Result", "https://github.com/geode-sdk", read(SDK, "LICENSE.txt")),
    ("{fmt}", "https://github.com/fmtlib/fmt", dep("fmt")),
    ("nontype_functional", "https://github.com/geode-sdk/nontype_functional", dep("nontype_functional")),
    ("arc", "https://github.com/dankmeme01/arc", dep("arc")),
    ("asp", "https://github.com/dankmeme01/asp2", dep("asp2")),
    ("The GNU C++ Library's headers (Android, GD 2.2081)", "https://gcc.gnu.org/libstdc++",
     "Copyright (C) 2001-2014 Free Software Foundation, Inc.\n"
     "GNU General Public License, version 3 or later (the text is in the file LICENSE, next to this one), with the GCC\n"
     "Runtime Library Exception, version 3.1:\n\n" + read(ROOT, "tools", "gcc-exception-3.1.txt")),
    ("Roboto, the menu's font", "https://github.com/googlefonts/roboto-2",
     "Copyright 2015 Google Inc. All Rights Reserved.\n\n" + read(ROOT, "tools", "apache-2.0.txt")),
]

out = ["GucciBot is free software under the GNU General Public License, version 3 (the file LICENSE, next to this one).",
       "It is built on the work below. Each part keeps its own license, and this file has their notices.",
       "The short list, with what each part does: https://github.com/Nigelx1/GucciBot/blob/master/THIRD_PARTY.md", ""]
for name, url, text in ENTRIES:
    out += ["=" * 100, name, url, "=" * 100, "", text, "", ""]
path = os.path.join(ROOT, "resources", "THIRD_PARTY_LICENSES.txt")
with open(path, "w", encoding="utf-8", newline="\r\n") as f:
    f.write("\n".join(out))
print(f"{path}: {len(ENTRIES)} entries, {os.path.getsize(path)} bytes")
