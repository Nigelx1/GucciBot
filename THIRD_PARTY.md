# What GucciBot is built on

The code, libraries, fonts, songs and sounds inside GucciBot, what each one does, and its license where it has one. The mod comes with the license texts of these parts, in `LICENSE` and `THIRD_PARTY_LICENSES.txt`. The libraries built into FFmpeg are listed on [FFmpeg's own pages](https://ffmpeg.org/general.html#External-libraries). Exact versions are in [CMakeLists.txt](CMakeLists.txt) and the [build workflows](.github/workflows).

The people behind GucciBot are in the [credits](README.md#credits).

## The bots GucciBot is built from

GucciBot is under the GPL-3.0 because Silicate is.

| What | What it does here | License |
|---|---|---|
| [Silicate](https://git.puppy.lgbt/silicate/silicate), by peony | The engine is a port of it: recording, playback, practice checkpoints, tick rate. Parts of the renderer, hitboxes, HUD and safe mode too. | GPL-3.0 |
| anticroom's Silicate fork | Calculate, sub-tick CBF recording, the render intro card | GPL-3.0 |
| Absense, by Absent | The Pathfinder's default engine, the look-ahead behind the path preview, the Frame Editor's rules for moving and adding clicks, Replace All, the respawn timer, and the autoclicker's black orb loop. Check Macro is rewritten from it, and Assistant Access follows its design and took some of its tools. | GPL-3.0 |
| [nat-converter](https://github.com/peonii/nat-converter), by peony | How the macro converter reads most of the older bots' files | Used with her permission |
| [Frame Window Counter](https://github.com/hyper-5/frame-window-counter), by C0nscious | The code of the L* score. The formula and its default numbers are [NaN GD's](https://nandl.pages.dev/#formula). | MIT |

## Libraries inside the mod

| What | What it does here | License |
|---|---|---|
| [Geode](https://github.com/geode-sdk/geode) and its [bindings](https://github.com/geode-sdk/bindings), [TulipHook](https://github.com/geode-sdk/TulipHook), [matjson](https://github.com/geode-sdk/json) and [Result](https://github.com/geode-sdk/result) | The mod loader GucciBot runs on, and the kit it's made with. You install the loader itself separately. | Boost 1.0 (the bindings state none) |
| [Dear ImGui](https://github.com/ocornut/imgui), with [stb](https://github.com/nothings/stb) and the ProggyClean font inside it | Draws the menu | MIT |
| [gd-imgui-cocos](https://github.com/matcool/gd-imgui-cocos) | Connects the menu to Geometry Dash | MIT |
| [SafetyHook](https://github.com/cursey/safetyhook) | Puts the engine's hooks inside the game's code (Windows) | Boost 1.0 |
| [Zydis](https://github.com/zyantific/zydis) and [Zycore](https://github.com/zyantific/zycore-c) | Read machine code for SafetyHook (Windows) | MIT |
| [zlib](https://zlib.net) | Packs and unpacks pictures, macros and .zip files | zlib |
| [fmt](https://github.com/fmtlib/fmt) | Builds text | MIT |
| [arc](https://github.com/dankmeme01/arc) and [asp](https://github.com/dankmeme01/asp2) | Background work, like the update check | MIT |
| [nontype_functional](https://github.com/geode-sdk/nontype_functional) | A small helper for callbacks | BSD-2-Clause |
| GNU C++ Library headers | Reading the game's lists and text (Android) | GPL-3.0 with the GCC Runtime Library Exception |

The game brings its own engine and libraries (cocos2d-x, FMOD and others). GucciBot uses the ones in your copy of the game and doesn't ship them. Tools that only build the mod aren't listed here.

## Shipped next to it

| What | What it does here | License |
|---|---|---|
| [FFmpeg](https://ffmpeg.org) 8.0.1, with x264 and other encoders built in | Makes your videos (Windows and Mac). The files come from [guccibot-build-files](https://github.com/Nigelx1/guccibot-build-files). | GPL-3.0 or later |
| [Roboto](https://github.com/googlefonts/roboto-2) | The menu's font | Apache-2.0 |

The small network behind the Pathfinder's AI engine is GucciBot's own. It was trained on macros of human play, and then on its own runs.

## Songs, sounds and video

These belong to the people who made them. GucciBot is free and never charges for them.

| What | Where it plays |
|---|---|
| Waka Flocka Flame, "Grove St. Party" | BIG BRRRR, GucciBot's own (and every theme without a song of its own) |
| Gucci Mane, "St. Brick Intro" | BIG BRRRR, BrrrBot |
| Gucci Mane, "Lemonade" | BIG BRRRR, LemonadeBot |
| Speaker Knockerz, "Freak Hoe" | BIG BRRRR, KnockerzBot |
| Tech N9ne, "Red Kingdom" | BIG BRRRR, Red Kingdom |
| Wiz Khalifa, "We Dem Boyz" | BIG BRRRR, RomoBot |
| Sexyy Red and Tay Keith, "Pound Town" | BIG BRRRR, SexyyBot |
| Toosii, "Favorite Song" | BIG BRRRR, the ToosiiBot themes |
| Nino Breeze, "Type a N-" | BIG BRRRR, MaybachBot |
| Tee Grizzley, "First Day Out" | BIG BRRRR, GrizzleyBot |
| Saweetie, "My Type" | BIG BRRRR, SaweetieBot |
| Blac Youngsta, "Booty" | BIG BRRRR, YoungstaBot |
| jeffusan, ["Tokyo Nights"](https://www.newgrounds.com/audio/listen/363217) | The Jupiter My Favourite Trainer: it's the level's own song |
| Juice's GucciBot song | Juice's name on the Credits page |
| Gucci Mane saying "Brrr", from a clip by @Overkill_MSA | Calculate's frame windows: the Default Look's Brrr |
| The default bells: from Vision's Silent Clubstep video (windows of 0 and 1 frames), and Vexorc's "Bell Ding Sound EFFECT" (2 and up) | Calculate's frame windows, until you pick other sounds |
| NaN GD's bells | Calculate's frame windows: **All Bells**, and the Default Look with bells on |
| The Clickbot click pack, by Nigel | Click sounds, and the Survival Indicator's click cue |
| Nigel's [Jupiter My Favourite showcase](https://www.youtube.com/watch?v=wxyYAuMYq5o) | Video Mode in the Jupiter My Favourite Trainer |
| The Jupiter My Favourite macro, by Nigel | The clicks the Jupiter My Favourite Trainer teaches |

## Learned from, with no code taken

- The rest of the macro converter is GucciBot's own. The `.tcm` one follows [tcm-rs](https://github.com/tcbot-gd/tcm-rs) by tcbot.pro (MIT), the `.gdr` one follows [GDReplayFormat](https://github.com/maxnut/GDReplayFormat) by maxnut, the `.ttr3` one follows ToastyReplay's file layout, and the newer `.slc` ones follow Silicate's own format.
- Several of Calculate's options were written from the public changelogs of Antic's Counter, by anticroom.
- Click Indicators follow the options of [Bogdaner09's mod](https://github.com/Bogdaner09/mod).

## ToastyReplay

GucciBot started out as a fork of [ToastyReplay](https://github.com/ToastexGD/ToastyReplay) by ToastexGD, and ToastyReplay's source code was used in GucciBot up to and including 2.0.0-beta.2. That code was removed on 2026-10-02 (commit `385a5f7`); versions after 2.0.0-beta.2 contain none of it.

## Something missing?

If your work is in here and this page gets it wrong, please [open an issue](https://github.com/Nigelx1/GucciBot/issues).
