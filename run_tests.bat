@echo off
REM Offline tests: the GBR6 sub-tick and TPS sections, Check Macro, Macro Tools, the random teleport's pick, the animations' time under Frame extrapolation, the ticks around a macro's TPS change, other bots' formats, the menu art's PNG reader, Share my windows' picture and macro file, Hitborders' shapes, the AI pilot's networks, Ship Steering's controller, Save's rule, the queues, the Trainer lane's rules, Possible positions' math, the update checker's release files, Calculate's bands and settings import, the check every JSON text a player hands the mod passes, the holds a pause ends, Compact Mode's tab hotkeys, macro names in any language, the GD 2.209 safety block's words, and the Frame Editor's rules.
REM Offline tests: the GBR6 sub-tick and TPS sections, Check Macro, Macro Tools, the random teleport's pick, the animations' time under Frame extrapolation, other bots' formats, the menu art's PNG reader, Share my windows' picture and macro file, Hitborders' shapes, the AI pilot's networks, Ship Steering's controller, Save's rule, the queues, the Trainer lane's rules, Possible positions' math, the update checker's release files, Calculate's bands and settings import, the check every JSON text a player hands the mod passes, the holds a pause ends, Compact Mode's tab hotkeys, macro names in any language, the GD 2.209 safety block's words, the menu's size as Text size changes, and the Frame Editor's rules.
REM Offline tests: the GBR6 sub-tick and TPS sections, Check Macro, Macro Tools, the random teleport's pick, the animations' time under Frame extrapolation, other bots' formats, the menu art's PNG reader, Share my windows' picture and macro file, Hitborders' shapes, the AI pilot's networks, Ship Steering's controller, Save's rule, the queues, the Trainer lane's rules, Possible positions' math, the update checker's release files, Calculate's bands and settings import, the check every JSON text a player hands the mod passes, the holds a pause ends, Compact Mode's tab hotkeys, macro names in any language, the GD 2.209 safety block's words, safe mode's rules about one attempt, and the Frame Editor's rules.

setlocal
REM Always this folder's own files. Started from another folder, this used to compile and test that
REM folder's copy of the code (seen 2026-12-22: a worktree's run had tested master's files).
cd /d "%~dp0"
set VCVARS="C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist %VCVARS% (
    echo Could not find vcvars64.bat -- edit the path at the top of this file.
    exit /b 1
)

call %VCVARS% >nul 2>&1
if not exist build mkdir build

REM GBR6's sub-tick and TPS sections, and the encoder keeping buttons. /O2 /MD to match the mod's build.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_gbr6_tests.cpp src\core\gbr6_format.cpp /Fe:build\run_gbr6_tests.exe /Fo:build\ || exit /b 1

build\run_gbr6_tests.exe || exit /b 1

REM Macro problem check (Absense's editor Problems, over GucciBot's actions).
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_macrocheck_tests.cpp /Fe:build\run_macrocheck_tests.exe /Fo:build\ || exit /b 1

build\run_macrocheck_tests.exe || exit /b 1

REM Macro Tools: trim, merge, diff and TPS changes (src/tools/macro_ops).
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_macroops_tests.cpp src\tools\macro_ops.cpp src\core\gbr6_format.cpp /Fe:build\run_macroops_tests.exe /Fo:build\ || exit /b 1

build\run_macroops_tests.exe || exit /b 1

REM The random teleport's pick (src/core/teleport_pick.hpp), which seeded teleports use off Windows.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_teleport_tests.cpp /Fe:build\run_teleport_tests.exe /Fo:build\ || exit /b 1

build\run_teleport_tests.exe || exit /b 1

REM The time GD's animations get with Frame extrapolation on (src/core/drawn_time.hpp): it adds up to the level's own
REM at every TPS, FPS, Game speed and slow motion, however the ticks are split over updates, and never runs backward.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_drawntime_tests.cpp /Fe:build\run_drawntime_tests.exe /Fo:build\ || exit /b 1

build\run_drawntime_tests.exe || exit /b 1

REM A macro's TPS change and the ticks of a drawn frame (src/core/tick_plan.hpp): which change comes next, every tick
REM counted at its own length, and no time lost or run twice over frames of any length.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_tickplan_tests.cpp /Fe:build\run_tickplan_tests.exe /Fo:build\ || exit /b 1

build\run_tickplan_tests.exe || exit /b 1

REM Other bots' formats (src/tools/macro_convert): every writer round-trips. zlib comes from the
REM mod's own build, so build the mod once first.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src /I build\_deps\zlib-src /I build\_deps\zlib-build ^
   tools\run_convert_tests.cpp src\tools\macro_convert.cpp src\core\gbr6_format.cpp build\_deps\zlib-build\zlibstatic.lib ^
   /Fe:build\run_convert_tests.exe /Fo:build\ || exit /b 1

build\run_convert_tests.exe || exit /b 1

REM JupiterBot's art read the way the mod reads it (src/ui/png), as in resources/jupiter and as the
REM packager stores it in the .geode, against the tables that place it (src/ui/pages/jupiter_art.hpp);
REM SolarBot's, as in resources/solar, against its own (src/ui/pages/solar_art.hpp);
REM GucciBot's mark, as in resources/brand and as packaged (src/ui/brand.cpp), with the halving
REM ui/art does before a texture (png::halve, fit, drawnBounds);
REM and the reader against Pillow on every kind of PNG (tools/testdata/png, from
REM tools/make_png_tests.py). zlib as above.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src /I build\_deps\zlib-src /I build\_deps\zlib-build ^
   tools\run_art_tests.cpp src\ui\png.cpp build\_deps\zlib-build\zlibstatic.lib ^
   /Fe:build\run_art_tests.exe /Fo:build\ || exit /b 1

build\run_art_tests.exe || exit /b 1

REM Share my windows' picture (src/ui/share_draw) and the PNG writer it saves with (png::encode): round
REM trips through the reader, and sample cards (dark, light, no score) drawn with the menu's fonts, written
REM to build\share_sample_*.png to look at. zlib as above; stb_truetype is imgui's copy.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src /I build\_deps\zlib-src /I build\_deps\zlib-build /I build\_deps\imgui-src ^
   tools\run_share_tests.cpp src\ui\share_draw.cpp src\ui\png.cpp build\_deps\zlib-build\zlibstatic.lib ^
   /Fe:build\run_share_tests.exe /Fo:build\ || exit /b 1

build\run_share_tests.exe || exit /b 1

REM Share my windows' macro file (src/tools/share_bundle): the .zip with a macro and its sidecars packs and
REM unpacks byte for byte, and a damaged, cut, oversized or path-laden one is refused. zlib as above.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src /I build\_deps\zlib-src /I build\_deps\zlib-build ^
   tools\run_bundle_tests.cpp src\tools\share_bundle.cpp build\_deps\zlib-build\zlibstatic.lib ^
   /Fe:build\run_bundle_tests.exe /Fo:build\ || exit /b 1

build\run_bundle_tests.exe || exit /b 1

REM Click packs from a .zip (src/tools/clickpack_zip): the pack wherever it is in the zip, other bots' folder
REM names, what's left out, names that aren't safe as paths, and what's refused. zlib as above.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src /I build\_deps\zlib-src /I build\_deps\zlib-build ^
   tools\run_clickzip_tests.cpp src\tools\clickpack_zip.cpp src\tools\share_bundle.cpp build\_deps\zlib-build\zlibstatic.lib ^
   /Fe:build\run_clickzip_tests.exe /Fo:build\ || exit /b 1

build\run_clickzip_tests.exe || exit /b 1

REM Hitborders' shapes (src/tools/hitborder_geom): each object's collision shape grown by the player's,
REM against point-by-point copies of GD's collision tests (rects, rotated boxes, saws, blocks, slopes).
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_hitborder_tests.cpp src\tools\hitborder_geom.cpp /Fe:build\run_hitborder_tests.exe /Fo:build\ || exit /b 1

build\run_hitborder_tests.exe || exit /b 1

REM The AI pilot's networks (src/ai/net) and its record expansion (src/ai/obs_core) against the
REM trainer's golden set in tools/ai/golden (python tools/ai/export.py golden): outputs within 1e-5,
REM the same decisions, the expansion bit for bit, broken weight files refused; self-training (src/ai/train):
REM the GBNN writer round-trips, the gradient matches a finite difference, the loss falls on a toy set.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_ai_net_tests.cpp src\ai\net.cpp src\ai\obs_core.cpp src\ai\train.cpp /Fe:build\run_ai_net_tests.exe /Fo:build\ || exit /b 1

build\run_ai_net_tests.exe || exit /b 1

REM Ship Steering's controller (src/analysis/ac/steer): the motion model's fit, handback from off the
REM line, the dwell between taps, the same taps twice, and no model from too few samples.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_steer_tests.cpp src\analysis\ac\steer.cpp /Fe:build\run_steer_tests.exe /Fo:build\ || exit /b 1

build\run_steer_tests.exe || exit /b 1

REM Save's rule (src/tools/save_target): write at once to a new file or the macro's own, ask before
REM replacing another macro's file, and the name Save as offers.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_savetarget_tests.cpp /Fe:build\run_savetarget_tests.exe /Fo:build\ || exit /b 1

build\run_savetarget_tests.exe || exit /b 1

REM The queues (src/tools/queue_core): the level IDs the Pathfinder queue takes, the macro names it saves
REM under, and the saved state a restart reads back.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_queue_tests.cpp /Fe:build\run_queue_tests.exe /Fo:build\ || exit /b 1

build\run_queue_tests.exe || exit /b 1

REM The Trainer lane's rules (src/trainers/lane_rules.hpp): a note's tier from its window, the early and
REM late allowance, the judgment and which note a press answers.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_lane_tests.cpp /Fe:build\run_lane_tests.exe /Fo:build\ || exit /b 1

build\run_lane_tests.exe || exit /b 1

REM Possible positions (src/tools/positions_core): the window from Calculate's mark, the shifts and
REM scripts the copies run, which part of a run counts, the envelope (cap, pinch, wide through a later
REM click), thinning that never narrows, culling and the fill.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_positions_tests.cpp src\tools\positions_core.cpp /Fe:build\run_positions_tests.exe /Fo:build\ || exit /b 1

build\run_positions_tests.exe || exit /b 1

REM The update checker's release files (src/core/update_files.hpp): which GD each file is for, so a GD
REM 2.2081 install is told about a release with a 2208 file and a GD 2.2091 install one with a 2209 file.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_update_tests.cpp /Fe:build\run_update_tests.exe /Fo:build\ || exit /b 1

build\run_update_tests.exe || exit /b 1

REM A pause ending every hold (src/hooks/pause_hold.hpp): the buttons a macro leaves down, by player side, and
REM the key-ups that come after the pause already let go.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_pausehold_tests.cpp /Fe:build\run_pausehold_tests.exe /Fo:build\ || exit /b 1

build\run_pausehold_tests.exe || exit /b 1

REM Calculate's bands (src/analysis/ac/band_pick.hpp): which band a window goes in, a whole band flooring a
REM sub-tick value, a decimal edge holding it as printed, and a sub-tick value between two bands counting in
REM the band below (Nigel's D13).
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_bandpick_tests.cpp /Fe:build\run_bandpick_tests.exe /Fo:build\ || exit /b 1

build\run_bandpick_tests.exe || exit /b 1

REM Calculate's settings import and export (src/analysis/ac/fw_import_rules.hpp): what Paste settings and Import
REM from file take or refuse, one setting read, clamped or refused, and floats written short that read back as the
REM same float. matjson (Geode's JSON library) and its Result header come from the mod's own build, so build the
REM mod once first.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src /I build\_deps\json-src\include /I build\_deps\result-src\include ^
   tools\run_fwio_tests.cpp build\_deps\json-src\src\dump.cpp build\_deps\json-src\src\impl.cpp ^
   build\_deps\json-src\src\parser.cpp build\_deps\json-src\src\value.cpp ^
   /Fe:build\run_fwio_tests.exe /Fo:build\ || exit /b 1

build\run_fwio_tests.exe || exit /b 1

REM The check in front of matjson::parse (src/tools/json_guard.hpp and json_parse.hpp) for every JSON text a player can
REM hand the mod: a text nested too deep, and (where matjson reads decimals with std::stod: Android, macOS, iOS) a decimal
REM stod throws on, are refused before they can end the game; real files of every format pass and parse as before.
REM matjson as above.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src /I build\_deps\json-src\include /I build\_deps\result-src\include ^
   tools\run_jsonguard_tests.cpp build\_deps\json-src\src\dump.cpp build\_deps\json-src\src\impl.cpp ^
   build\_deps\json-src\src\parser.cpp build\_deps\json-src\src\value.cpp ^
   /Fe:build\run_jsonguard_tests.exe /Fo:build\ || exit /b 1

build\run_jsonguard_tests.exe || exit /b 1

REM Compact Mode's tab hotkeys (src/hacks/key_chord.hpp): a key with Shift held, how its button takes one, and a
REM press kept from the game kept whole, its repeats and its release too.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_keychord_tests.cpp /Fe:build\run_keychord_tests.exe /Fo:build\ || exit /b 1

build\run_keychord_tests.exe || exit /b 1

REM Macro names in any language (src/tools/path_text.hpp and macro_names): a path as UTF-8 and back, the names an
REM older version garbled, and their one-time rename: a name that's taken, a game that closes halfway, a file in use.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_macronames_tests.cpp src\tools\macro_names.cpp /Fe:build\run_macronames_tests.exe /Fo:build\ || exit /b 1

build\run_macronames_tests.exe || exit /b 1

REM The menu window's size and place as Text size goes past 1.40x and back (src/ui/menu_fit.hpp): untouched at 1.40x
REM and under, back exactly where it was, inside the screen while it's big, and the player's own changes kept.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_menufit_tests.cpp /Fe:build\run_menufit_tests.exe /Fo:build\ || exit /b 1

build\run_menufit_tests.exe || exit /b 1

REM The GD 2.209 safety block in Settings > Diagnostics (src/hacks/safety_report.hpp): what's wrong reads as wrong,
REM what waits for GD's file says so, and what's fine reads as fine. It is how a phone and a Mac are tested.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_safety_report_tests.cpp /Fe:build\run_safety_report_tests.exe /Fo:build\ || exit /b 1

build\run_safety_report_tests.exe || exit /b 1

REM Safe mode's rules about one attempt (src/hacks/run_rules.hpp): what marks it as cheated and what is kept from counting.
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_run_rules_tests.cpp /Fe:build\run_run_rules_tests.exe /Fo:build\ || exit /b 1

build\run_run_rules_tests.exe || exit /b 1

REM Frame Editor rules (src/tools/edit_core, ported from Absense's macro editor).
cl /nologo /std:c++20 /EHsc /O2 /MD /I src ^
   tools\run_edit_tests.cpp src\tools\edit_core.cpp /Fe:build\run_edit_tests.exe /Fo:build\ || exit /b 1

build\run_edit_tests.exe
exit /b %ERRORLEVEL%
