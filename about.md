# GucciBot 2.1.0

> Frame perfect. Ice cold. Brrr.

GucciBot is a Geometry Dash macro bot built on Silicate's physics engine, with a hypercompressed replay format and a full practice-trainer system -- one dedicated tab built around Jupiter My Favourite, and a second general-purpose one that works with any of your own saved macros.

**Website:** [guccibot.net](https://guccibot.net)

**Stuck, or got a question?** Ask in the Discord server, [Nigel's Neighborhood](https://discord.gg/m95NUPdbpJ). **Found a bug?** Open an issue on [GitHub](https://github.com/Nigelx1/GucciBot/issues) and attach the newest file from `geode/logs`.

## Requirements

- Geometry Dash 2.2081 on Windows, macOS, iOS or Android, Geode 5.10.1+ (macOS, iOS and Android are experimental: see Platforms)
- Don't run **ToastyReplay Lite**, **Silicate** or **Antic's Counter** enabled at the same time -- GucciBot can't run live alongside any of them, so it stands down until the other one is turned off or uninstalled.

## Platforms

Windows is GucciBot's home, and where all of it has been tested. Since 2.0.0-beta.3 it also runs on **macOS, iOS and Android**. It's still experimental there: it has been played on an Android phone, but the rest has had little testing, so if something looks wrong, open an issue. On a phone the menu opens from the **GucciBot** button in the pause menu, fills the screen and scrolls when you drag it; **Menu size** in Settings makes it bigger or smaller. The Mac build runs on Apple silicon and, since 2.0, on Intel Macs too, though nobody has run it on an Intel Mac yet. On a Mac the menu key's default is **Option**, and the pause-menu button is there too. On iOS no key reaches GucciBot, so Settings > Keybinds says so instead of offering keys.

On GD 2.2091, Mac, Android, iPhone and iPad are new in 2.1, and as far as we know, nobody has run them on a real Mac, phone or tablet yet. **On iPhone and iPad with GD 2.2091, safe mode doesn't work yet:** anything the bot does can count as your own progress and be sent to GD's servers.

What still needs Windows:

- The **Pathfinder's** trigger model. Since 2.0 the Pathfinder runs on Mac and phones too (every engine), without it, so levels with move and rotate triggers fail more often there; not tested on a device yet.
- **Rendering** and **Video Mode** on iOS and Android: GucciBot doesn't ship FFmpeg for phones yet. Since 2.0 they work on Windows and Mac (the Mac with its own FFmpeg libraries, encoding with Apple's VideoToolbox by default; not tested on a Mac yet).
- Tick rates under 162 TPS, and **High TPS Precision**.
- The trigger model behind the look-aheads. Elsewhere, Show Trajectory, Frame Extrapolation, Prevent Death's look-ahead, Find Best Tick and the Survival Indicator carry moving objects at the speed they have, without the triggers that change or turn them later.
- Seeded screen shake: off Windows, screen shake uses GD's own random, not the macro's seed. Random teleports are seeded on Mac and phones too since 2.0, so a macro through one should replay there (not tested on a device yet).

---

## GBR6 Hypercompressed Format

- 2 bytes per input. Matches yBot file sizes for human gameplay.
- **Tap encoding** — wave/ship press+release pairs stored in 1 entry instead of 2. 50% smaller for those sections automatically.
- **Autoclicker delta compression** — a steady run of jump clicks (8 or more, each held for the same 1 to 15 ticks and released for the same 1 to 15) is stored as its pattern and a count: 4 bytes for every 65,535 clicks, where each click would otherwise take 2. The bot stores the *description* of the pattern, not the output. Swift clicks, more than one click per hold and the black orb UFO loop are stored click by click.
- Old GucciBot 1.x macros (the BRR format from before GBR6) convert in the game, with the other bots' macros below, and a 1.x macro picked as a Trainer macro loads through the same converter.

## Other Bots' Macros

- **Convert in one click** — drop another bot's macro in the replays folder and **Saved macros** lists it under *From other bots* with its format and a Convert button (or Convert all). **Import a macro** takes one from anywhere instead, a GucciBot macro too, or a .zip from someone's Share my windows (the macro arrives with its windows). The original stays where it was, and a copy dated the day it was first imported is kept in `replays/imported`, where the picker opens on Windows and macOS. The macro it becomes is selected (loaded) right away, unless you're recording, the macro you have open isn't saved yet, or Calculate or the Pathfinder is running; importing the same file again selects that macro instead of making a second one.
- **27 formats read**: GDR (Mega Hack, Macrobot, xdBot and more; binary and JSON), GDR2, Silicate (.slc v1 to v3, and anticroom's .scbf1 with its sub-tick clicks), TcBot (.tcm, practice sessions flattened to one run), ToastyReplay (.ttr3), yBot, xdBot, Mega Hack Replay, Echo, OmegaBot 2, ReplayBot, zBot, KD-Bot, Rush, Fembot, xBot, URL, TASBot, plain text, and GucciBot 1.x's old .brrr.
- **Export as** any of 21 of them from a macro's "..." menu, into `replays/exports`, with a note on anything the format can't hold.
- Silicate and yBot count frames one behind GucciBot, so their macros are lined up for you. If another bot's macro dies early after converting, **Shift frames** nudges it a frame or two either way.

## Engine

- Silicate's full physics engine — exact GD 2.2081 offsets, proper TPS bypass, SSB fix, lock delta, frame extrapolation
- Intentional deaths, backwards stepping, mirror inputs, maintain gravity, auto-flip, prevent death
- **Practice checkpoints, captured whole** — placed between physics steps and captured in that same instant, as Silicate does: players, level, RNG and all. A macro recorded through respawns plays back exactly like one recorded straight through.
- **Record from where a macro is** (Macro page, Mode) — switch to Record while a macro plays and the recording carries on from that frame: the rest of the macro is cut, and any button it holds is let go. Play one to its end and switch to add to it. Do it in practice mode with a checkpoint placed: a death takes you back to the checkpoint, as when recording. A death with no checkpoint to go back to, or in normal mode, starts the recording over.
- **Deterministic levels.** A macro now replays against the level it was recorded on rather than a slightly different one each attempt: object variance, Random triggers, and the teleport and shake RNG are all derived from the macro's own seed, and checkpoints capture and restore every one of them. Levels built around Random triggers are replayable at all for the first time. In plain play, with no macro recording or playing, GD keeps its own random, so Random triggers and shake pick fresh every attempt, as in the unmodded game.
- **High TPS Precision** (optional) — GD rounds vertical velocity to a fixed step no matter the tick rate, so running above the rate a macro was recorded at throws away the precision those extra ticks buy. This scales the step with the rate. Off by default, because it changes physics.
- **Lock Delta** (Hacks > Engine, on by default) — GD gets exactly one physics step per tick.
- **Game speed** — typed, anything from 0.01x to 20x (Macro page). **Audio pitch follows speed** (Hacks > Engine, on by default) plays the music and sounds faster or slower with it; off, they keep their normal pitch.
- **Block inputs during playback** (Macro > Recording and playback, on by default, as in Silicate) — while a macro plays, only the macro presses buttons. Off, your own clicks reach the game too.
- **Sub-tick clicks (CBF recording)** (Macro > Recording and playback) — records each click at the point inside the tick you actually pressed it, from the time the game notes for each press, and plays it back there. Saved in the macro; older versions still open it, with the clicks on the tick. While you record, the card counts this attempt's clicks: how many were placed inside the tick and how many stayed on its edge (releases are placed the same way, but only clicks are counted). It records on whole ticks while Input FPS is set below the tick rate, and the card says so. **Sub-tick preview** (Hacks > Prediction, Step through the tick) steps through a tick in splits while frame advancing, showing where your hitbox would be and the hold and release paths from that point.
- **Click Between Frames friendly** — Syzzi's Click Between Frames and chizz's Superb Input Precision apply clicks outside the game's normal input path, where a bot records them, so GucciBot pauses them while it's recording or playing and puts them back exactly as they were the moment it's idle.
- **Frame Pacing** (Hacks > Frame pacing) — Real Time, a fixed number of ticks per drawn frame, or a dynamic limit that measures how long a tick takes and aims for a target frame rate. Fixed can **Scale with the tick rate** (Silicate's Use Visual Updates, on by default, as in Silicate): the limit is multiplied by the tick rate over GD's FPS setting (keep GD's FPS at your monitor's refresh rate), so a limit of 10 at 240 TPS and 60 FPS becomes 40, and 1000 TPS keeps full speed on a 60 FPS screen.
- **RNG Lock** — record with a fixed seed of your choosing. Safe mode counts it as a cheat while you record.
- **Prevent Death** (Hacks > Engine) pauses the game on the tick you die, and with Backwards stepping on (Macro > Frame stepper) steps back to the tick before, so you can go again from there. **Stop before a death** (Hacks > Prediction) looks four ticks ahead and pauses just before the hit instead. **Find Best Tick** steps forward trying your next click on every tick and stops on the one that survives longest.
- Hitbox trail dedupes consecutive samples landing on the same on-screen pixel (camera-zoom aware), instead of drawing every sample

## Autoclicker

- Fully independent Hold Ticks / Release Ticks / Clicks Per Hold per player -- no more one shared setting forced onto both
- One-shot **Copy to Player 2** (the *Same as Player 1* row), not a permanent link -- keep tweaking either side afterward
- **Only while holding** — auto-clicks only while you actually hold the jump input yourself: a key, a click or a touch, for player 1 or player 2
- **Swift Clicks** — each click released on the same tick it was pressed
- **Black orb UFO loop** — a fixed five-tick tap-and-hold loop recorded from a black orb UFO spam at 720 TPS

## Practice & Analysis

- Macro diff viewer — compare two replays frame by frame
- Frame-window analyzer ("Calculate") — per-click timing windows measured against the real game engine, rebuilt in 1.8 on anticroom's Silicate analyzer. Two algorithms (Time-Based and Recovery Range), sub-tick CBF measurement that reads windows finer than a single frame, and a full settings tab: how far a shifted input has to survive, how much room to leave before the next one, which inputs to measure, and how much of each frame to spend. Color bands with per-band marker shapes (circle, star, spiral, polygon, as a single outline, an inner ring or filled) or your own image in place of the shape, a pulse on the marker or its label with your own fade-in, hold and fade-out, per-band sounds (the Bells by default, or every band to the Brrr or the Bells in one press), and an in-level legend counting how many clicks landed in each band. **Ring thickness** sets how thick the plain ring is. A band's **Pulse color** fades the marker and label to a color of your choice as they pulse. **Legend groups** put several bands on one legend row with their counts added up (Share my windows' picture uses the same rows). **Choose a sound** and **Choose a picture** bring your own files onto a band, and **Import folder** brings in a whole folder of them. **Band sound packs** save your band sounds under a name as one .zip to share, and **Import a pack** puts them on your bands without replacing any of your own files. **Default Look** draws it all like the counter in NaN GD's videos instead: a plain ring per input in the same colors, the number on its left, the same 9-10 / 7-8 / 5-6 / 4 / 3 / 2 / 1 legend, and the Brrr or NaN GD's bells; your own bands stay as they are. Change the look mid-level and the markers of the last few seconds are drawn again in it. **Text in the level** (Calculate > Overlay) puts your own words above any measured input, with GD's color tags, a size and a height, saved with the macro's windows. Results save alongside the macro. Each test runs to the same tick anticroom's own analyzer stops at, a test that starts just before a slope gets the slope's launch as real play does, and a sub-tick test first moves the inputs after the click with it, then holds them still if that dies. **Counting rules** — Balanced (the strict count, the default), Accuracy (Recovery Range at 2) and Absolute (Accuracy, with each test run past the next input) — set how it counts in one press. **Presets** (new in 2.1) are ready-made settings in one press, each asking first: Speed for a quick look, Accuracy for final numbers (longer tests and finer sub-tick windows), Nigel's for how Nigel has it, his look and bells included, and Defaults for the way back to the normal count. **Max window** stops counting an input at N frames and marks it N+. **Copy info** puts the precision and window breakdown on the clipboard in the format NaN GD uses in video descriptions. It mutes the game while it runs, and **Leg trail** (Advanced) draws each test in the level as it plays. **Dependent Pair Search** re-measures an input with the one before it moved across its own window; **Test** re-runs the last few inputs while you record; and any input under the playhead can be labeled by hand. **Dash orb releases** (new in 2.1, on by default) gives letting go of a dash orb a window of its own in every gamemode, so a level with dash orbs can count more windows than in 2.0.2. The **Joint setup sweep** tests clicks that depend on each other together and shows their real range; **Across releases** (new in 2.1, off by default) lets it work in cube, ball, UFO and spider too. The whole frame-window trend started with NaN GD, and the L* precision number GucciBot puts on a macro comes from NaN GD's formula, published at [nandl.pages.dev](https://nandl.pages.dev/#formula). NaN GD is careful to say frame windows alone don't determine difficulty, and GucciBot says the same. Hitborders and their possible-positions band were NaN GD's ideas too; NaN GD isn't involved.
- **Suggestions for suspicious clicks** — Calculate counts every click strictly. A tight one right after another input is also counted with Juice's Alignment-Independent method, and when that comes out wider, Windows by hand shows it next to Calculate's count ("my suggestion is x frames", one press to use it) and the Frame Editor flags the click. It skips the test runs whose results its answer never reads, so it finishes sooner, often much sooner on a long level.
- **Manual Frame Windows** (Calculate > Windows by hand) — every input of the macro in one table: type any window yourself, keep Calculate's, or take its suggestion. A window you type stays through the next Calculate run, and Clear goes back to Calculate's own count.
- **Share my windows** (the Calculate card, next to Copy info) — saves a 1600x900 picture of the macro's frame windows to the `shares` folder, drawn in your theme's colors: the level and macro, the legend's bands with their counts, the 8 tightest windows and the L* score as the Precision card shows it. Beside it goes a .zip with the same name, holding the macro and the files that make its windows, marks and path show (and its Trainer progress); anyone can open it with **Import a macro** and see the same windows. A macro with changes that aren't saved gets the picture alone. The card then says where both went, with an Open folder button on Windows and Mac.
- **Ship steering** (Calculate > Measurement; on by default) — based on anticroom's Antic's Counter, following its newer, stricter rule (beta.17's). A ship click or release that kills you at a shifted timing still counts if taps a person could make get you back to the macro's own inputs by the end of the normal test of that timing, and you then survive the macro's next click on them, the way you'd save it when playing. **Reaction time** (100 ms) is how long after the moved click ends (its release) steering can start. An input it widened reads "Calculate, steered" in the Windows by hand table, and Copy info says how many there were. Switch it off to count ship like every other mode.
- **Time cap** for Calculate (Calculate > Advanced; off until you set one) — a run that goes on longer stops and keeps what it measured. The in-level box shows how long it has run and roughly how long is left, and a notification says when it's done.
- **Check Macro** — lists anything in a macro that would desync playback: a press while already held, a release with nothing held, actions out of order, bad values
- TPS mid-macro changes, noclip accuracy display, macro trim/merge/surgery. Merge can keep the second macro's frame numbers, so two attempts at one level join at a frame you pick
- Bot settings presets, metadata editor, autosave at level end (on by default) and/or on a timer (a macro with no name waits until it has one), and a backup of a macro before a save overwrites it

## Pathfinder

Makes a macro for you. Open a level with nothing recorded, start Pathfinder, and it plays the level itself until it reaches the end -- then saves that run as a macro named after the level. The game's sound is off while it runs.

Pick the engine at the top of the Pathfinder page. **Search** is the default, and by far the stronger one: in Claude's test runs it has beaten all 22 of RobTop's main levels from a cold start (Deadlocked on an online copy of it). Under it, the **Search** row picks one of its two searches, Absense or Classic (both below). **AI** is an early AI: a small network, trained on human play and then on its own runs, decides each click. It comes with the mod, so its Start works, but it's weak and beats very few levels. **Practice** (on by default) keeps it trying a level: after each death it changes the decision most likely to be the mistake and tries again from just before it. With Practice on, the AI beat Stereo Madness, its own training level, after 7 seconds of practice. With Practice off, it plays alone and learns from its own best runs (self-training: slow, one level at a time, with small gains so far). When it beats the level, the run is saved as the macro **"AI - Level name"**, and when a run stops without beating it, its furthest attempt is saved as **"AI - Level name furthest"**. Both show up in Saved macros, with a number if that name is taken. **AI base** picks which AI a run starts from: the built-in one (the default), this level's self-trained one, your own, or one you imported. **Export** saves a trained AI as a file to share, and **Import** adds one somebody sent you, after checking that it's whole and made for this version.

**Absense** (Search's default) — Absent's pathfinder from Absense, ported in whole.

- **Looks before it clicks** — before each input it runs copies of the player ahead through the real level, with Silicate's physics for portals, orbs, pads and dashes and a model of the level's triggers, and plays the idea that lasts.
- **Plays where you can see it** — the level runs in real time while it plans the next stretch, with its progress in the corner.
- **Shows what it's trying** — with **Show the search** on (the default), the level shows the last paths it tried as faint lines while the game waits for a decision, a red dot where one dies, the best one so far brighter, and how many it has tried in the corner.
- **Goes back when it has to** — a dead end sends it back through Backwards Stepping's stored frames to try another way, and further back each time a spot keeps biting.
- **Has a backup plan when it's stuck** — before a stuck run gives up, it looks again from where it's stuck, this time also trying a press wherever a copy of the player passes an orb, and keeps the presses that get it further. It only runs once a run is stuck, so a run that never gets stuck plays the same as without it.
- **Can learn levels** — with **Remember solutions** on (off by default, so every search is cold), what got it past a spot is remembered per level and tried first the next time.
- **Maps the whole level** — **Show the level map** draws the gaps the player fits through, the choices (forks, orbs, pads, portals) and the parts that move; a copy of the player rides the level in the background to time what moves, without holding the game up. Shown in a level, safe mode counts it as a cheat: it shows the way through.
- **Plans a route through it** — **Show the planned route** draws the way through the whole level it would take. **Follow the planned route** set to **Route ideas** has each decision first try the way GD's physics finds to the route's next gate, and a dead end jump back to where it left the route. Set to **Route drives** (experimental), every decision aims at the next gate's best choice from where the player is (use or skip an orb, touch or avoid a pad or portal) and plays the way physics finds through it, only as far as that gate.
- **Starts how you like** — from wherever the level is, straight from the pause menu, or with **Start from the beginning** on, from frame 0 after a Full Restart.
- **Exact start flags** (on by default) — when it tries again from an earlier moment, each portal, orb, pad and trigger counts as used or not exactly as the game had it then.
- **Rotate triggers (experimental)** (off by default) — the search's copy of the level turns blocks the way the game's basic rotate triggers do, exactly. On some levels this makes the search slower or sends it another way, so it's off for now. Windows only for now (it needs the trigger model).

**Classic** — GucciBot's own search, still there.

- **Death is the signal** — it runs until GD's own collision kills it, then looks back from there for the press that gets further, skipping stretches where no input could have mattered.
- **Real backtracking** — every option it tries at a decision point is ruled out there for good; dead ends restore a real checkpoint further back.
- **Proves its own answer** — a solution only counts once it plays from the very start of the level on its own.
- **Agency Map** — an optional overlay showing, during a search (with Hide the search off), which frames an input could actually change.
- Strongest on Cube-style sections.

## Nigel's Jupiter My Favourite Trainer

A dedicated practice tab built entirely around one level, auto-loaded and ready the moment you open the mod:

- **Click Trainer** — a rhythm bar with a fixed line at the center; the macro's click/hold windows scroll through it at constant real-time speed. Pause, resume, reset, and skim by dragging the bar directly. Its **Style** can switch to **Lane**, Juice's osu!taiko-style design: notes sized by how tight Calculate counted each window scroll into a hit marker, a hold whose release matters is a slider, and every press is judged as it lands (PERFECT, EARLY 1f, LATE 2f, MISS), on the card or over the level. **Delay** (both styles, shared by both trainers) draws the trainer up to 200 ms ahead of the game for a screen that lags, or up to 100 ms behind; your timing is still judged by when the game got your press, and Video Mode's bar doesn't use it.
- **Your own clicks, live** — every press and release (click, spacebar, up arrow, W) shows up as its own white line alongside the macro's marks, for direct rhythm comparison. Optional looping with a fresh comparison each lap.
- **Click deviation readout** — how many frames early or late your last click was, compared to the macro.
- **Ghosts** — the macro's ghost and your own best-attempt ghost, drawn live in the level (in Jupiter My Favourite only). On this tab the macro's ghost needs one bot run first: the built-in macro is inputs only, so load a JMF macro on the Macro page, play it to the end with the bot once, then press **Use it** under Ghosts. Scrub freezes both at one point of the level to study it, and Reset stats clears your best attempt.
- **Segments** — mark and name the hard parts, with per-segment notes, auto-suggestions from click density, export/import codes, and segment looping (real auto-restart via a genuine practice checkpoint).
- **Stats** — attempts this session (counted like GD's own attempt counter; GucciBot's own resets and macro playback don't count), session best %, and a death-position heatmap.
- **Synced music** — the level's actual track, seeked to your current frame, muting the game's own audio so it doesn't clash.

## Trainer (Any Macro)

The same toolset as the Jupiter My Favourite Trainer, right next to it as its own tab, but pointed at whichever of your own saved macros you pick instead of one fixed level:

- **Macro picker** — load any of your saved macros in, swap at will.
- **Click Trainer, Ghosts, Segments, Stats** — identical to the JMF tab above, just scoped to your pick.
- **Synced music** — import your own track for it, with an adjustable sync offset (also added to the JMF tab).
- Stats and ghosts activate automatically when you're on the level the macro was recorded on -- or on any level, with a clear heads-up, for macros that don't carry a recorded level name. Picking another macro starts the best-attempt ghost over.

## Survival Indicator

A live green/red readout, right on screen while you play, for whether clicking *right now* survives what's coming:

- 4 styles — Ring, Classic, Converge, Pulse — with adjustable opacity, color, and lookahead window.
- Flash-on-click feedback and a pitch-shifted click cue tied to how tight the margin is.
- Metronome-based calibration per gamemode (the swing has its own), to line the cue up with your actual reaction lead/jitter.
- Accuracy/streak HUD (`Accuracy: N%  Streak: N (Best: N)`) tracked off the indicator's own safe/unsafe calls; it shows with the indicator on, and not while a macro plays.
- Safe mode counts it as a cheat: it shows the way through.

## Click Sounds

- A click when jump is pressed and a release sound when it's let go, from the built-in Clickbot pack or your own (Click sounds page; off until you turn it on).
- Soft sounds for quick re-presses and releases, volume up to 200%, a looping background-noise track, and a separate pack for player 2 in two-player levels.
- It clicks for a macro's inputs too, and optionally while rendering, so the clicks are in the video.
- Lists like the Demonlist don't take click sounds as click audio for a record, and the Click sounds page says so. Record your real clicks.
- Your own packs: import a pack's .zip, or put its folder in the clickpacks folder. A pack holds clicks, releases, softClicks and softReleases folders (WAV, MP3, OGG, FLAC or AIFF). Packs made for other bots usually work as they are.

## Click Indicators & Video Mode

Real click-timing feedback, and a synced video-review overlay on both trainers:

- **Click Indicators** — the macro's clicks coming at you over the level, built around Bogdaner09's free and open-source mod with every one of its options: badges, the player square and line, draining holds, taps and holds, player 2 colors, a timing offset and the rhythm lane. It shows a trainer's macro in that trainer's level, or the loaded macro on its own level, and scores you Perfect / OK / Miss. Safe mode counts it as a cheat: it takes the memory out of memory levels.
- **Video Mode** — a full-screen review overlay (no level needs to be open) riding the click bar's clock, for reviewing a run against the timing data. The Jupiter My Favourite tab plays the built-in showcase video with zero setup; the Trainer tab plays any video you pick. While it plays, its Opacity, Sync offset, Nudge and the Alignment Tool sit in a small **Video settings** window over the top of the video, folded until you open it. In its trainer's own level, where it follows your run, safe mode counts it as a cheat, as it does the ghosts.
- **Alignment Tool** — scrub the video directly to the frame of the first real click, then snap the sync offset to it in one press instead of nudging a slider by trial and error.

## Rendering

- Full gameplay capture to video via FFmpeg — configurable resolution, FPS, bitrate (0 lets the encoder pick the quality), codec (left blank, it picks a hardware encoder for your graphics card, and falls back to libx264 if that one won't open), and output extension.
- Audio captured straight from the game's own mix, with music, the game's own sound effects, and the level's SFX-trigger audio each at their own volume for the render — so a showcase can keep the sound a creator built into the level while dropping the death and orb noise the run makes.
- **Separate audio tracks** — optional 4-track output (combined mix, plus music, SFX, and frame-window cues each isolated) instead of one merged track.
- Frame-window markers and cues render into the video too, matching your live tier setup.
- **Fade in and out** — the picture fades up at the start and down at the end, with the audio on the same curve, so a render doesn't cut hard from black or hard to silence. 1.5 seconds each by default; either end can be set to zero.
- **Closing the game finishes the video** — close it during a render and the file is completed first, so what was rendered up to then can be played.
- **Asynchronous frame capture** — readbacks are pipelined through a ring of GPU buffers with fences, instead of stalling the game every single frame waiting for one to copy out.
- A render holds the view for its whole duration, so a resize, a DPI change or an alt-tab partway through no longer fights the output resolution.
- **Intro card** — an optional title card before the level, inspired by NaN GD: its name, your own lines, and your frame-window bands in their colors, fading in and out over black. Every line is yours to edit (Render > Intro card; a blank field hides that line), and a long level name shrinks so it clears the legend.
- **Hear it while it renders** — optionally plays the render's audio through your speakers as it records.
- **Render the next level I open**, and **leave the level when it finishes** — queue a render from the menu and walk away.
- **Presets** — save your render settings by name; **Showcase** sets up an 8K60 lossless render in one press, and **Basic** an everyday 1080p60 one, both saved as .mp4. A popup says when a render is done, the pixel format is yours to pick, and if FFmpeg is missing the Render page says so with a button to its folder.

## Themes

**Explicit content (off by default).** Some themes come with songs that have explicit lyrics, plus jokes and quotes to match. All of it stays off until you turn on **Explicit content** in Settings. It's suggestive lyrics and material, nothing graphic.

| Theme | Extension | Colors |
|---|---|---|
| GucciBot | `.brrr` | Gold |
| ToosiiBot (LSU) | `.toosii` | Purple + Gold |
| ToosiiBot (Syracuse) | `.toosii` | Orange + Navy |
| ToosiiBot (Sac State) | `.toosii` | Dark Green + Gold |
| JaBot | `.ja` | Navy + Light Blue |
| GiddeyBot | `.giddey` | Thunder Blue + Orange |
| BamBot | `.bam` | Heat Black + Red |
| SexyyBot | `.sexyy` | Hot Pink + Purple |
| JuiceBot | `.juice` | Coral + Teal |
| ButlerBot | `.butler` | Bulls Red + Black |
| SaweetieBot | `.saweetie` | Hot Pink + Plum |
| MaybachBot | `.maybach` | Platinum + Black |
| RomoBot | `.romo` | Silver + Navy |
| GrizzleyBot | `.grizzley` | Flare Red + Steel Black |
| Red Kingdom | `.redkingdom` | Pulsing Red + Black |
| LemonadeBot | `.lemonade` | Lemonade Yellow + Black |
| BrrrBot | `.icebrrr` | Ice Blue + Navy, with live snow falling behind the menu's cards |
| WakaBot | `.waka` | Grove Green + Black |
| YoungstaBot | `.youngsta` | Black + Red (223) |
| KnockerzBot | `.knockerz` | Teal + Black |
| RondoBot | `.rondo` | Celtics Green + White, on the TD Garden's parquet with a gold trim |
| SolarBot | `.solar` | Sun Yellow + Deep Orange, with Janet (Solar Flare's sun) in the corner of its dark sky and the planets riding their orbits around her |
| JupiterBot | `.jupiter` | JMF Yellow + Night Blue: the JMF Trainer's star chart at night, moon dial and skyline, on every page |
| GBot | `.gbot` | Charcoal + Steel Blue, to hide true greatness from da opps |

SolarBot, JupiterBot and GBot have no BIG BRRRR; it comes back with any other theme, as you left it. GBot moves in silence: the menu answers to GBot, the theme picker ducks into a plain dropdown in Settings > Look, and the JMF Trainer and Credits pages, the BIG BRRRR card and the macro list's theme tags lie low until you switch back. New macros save as `.gbot`. Geode's mod list still knows the real name, so don't let anyone scroll that far.

**Make your own** — a full theme editor (Themes page > **New custom theme**), not just a color picker: name, your own file extension, the complete color palette (accent, background, card, both text colors), corner radius and opacity, a pulsing accent and BrrrBot's snow if you want them, custom subtitle and brand tag, three quotes of your own that take turns under the page titles, and an optional Big Brrr track with its own BPM and drop offset. Saved and switchable right alongside the built-in themes. Share one with **Copy**, and add someone else's with **Paste** or **Import from file** (Copy and Paste haven't been tested yet).

## Extras

- **Auto safe mode** — on by default. While a cheat is on, the attempt doesn't count: no completion, no new best, no percentage saved, no stats, achievements, attempts or jumps added, nothing sent to the servers. What counts as a cheat is based on the Demonlist's rules for which mods are allowed: recording or playing a macro, Calculate or a Pathfinder running, noclip, speedhack, a tick rate other than 240, the autoclicker, Prevent Death, frame advance, Force Platformer, hitboxes or hitborders shown while you play (their Show on death switches don't count), Layout mode, No Mirror while it applies, the HUD's Touching orbs and Time warp readouts, and anything that shows the way through: Click Indicators, the Survival Indicator, Show Trajectory, the macro path, practice range, a trainer's ghosts, click bar or Video Mode in its own level, and the Pathfinder's level map, planned route and next gate. The Safe mode switch (Hacks > Gameplay) does the same all the time, cheat or not. Frame advance switched on and off, or hitboxes and Show Trajectory only looked at from the pause menu, mark the attempt too. Start positions work as normal, and GD's Testmode label stays out of the way. Turn auto safe mode off (Settings > Safe mode) and a small red dot shows in the top-left corner while a cheat is on; with **Green dot when clean** on, a green one shows while none is. The end screen gets its own mark in the corner, whether auto safe mode is on or off: red if a cheat was on at any point in the attempt, green (with Green dot when clean on) if none was. Renders never show either one, so a render is clean footage.
- **Legit only** (Hacks > Gameplay, under Safe mode; off by default) — one switch that turns off everything safe mode counts as a cheat and keeps it off: each one's control is grayed out with "Legit only is on" under it, and its hotkey only says so. Your own settings are kept aside, and turning Legit only off gives every one of them back. While it's on, no macro plays or records, Calculate, the Pathfinder and frame advance can't run, and the game stays at 240 TPS and 1.00x speed, so turn it off to render a macro.
- **Setup check** — warns about the settings that break GucciBot's engine: GD's Auto-Checkpoints, other mods' practice fixes, Frame Extrapolation in Mega Hack or QOLMod, and other bots loaded alongside. It also names a second GucciBot file in Geode's mods folder, which Geode lists as invalid, and says which one to delete. Once per launch, on the Macro page, and when you hit Record or Play. It never changes another mod's settings.
- **Disable bot** — the GucciBot switch at the top of Settings takes GucciBot out of the game without a restart: every hook and patch comes out, and the menu keeps only the switch that brings it back.
- **Frame Editor** — a timeline view of a macro's inputs. Every press is a bar you can drag, stretch or shorten, with undo and redo, an overview strip for long macros, and separate lanes for player 2.
- **Assistant Access** — an optional local server (Settings) for an AI assistant on your computer. It can read what the bot is doing (the frame, the loaded macro, Calculate's windows, Pathfinder's progress, GucciBot's own logs) and drive the game: step it, press jump, switch between recording and playback, load a macro, run Calculate or the Pathfinder, turn on practice mode and place checkpoints, open a level (downloading an online one) or leave it, and save and restart Geometry Dash. Off by default. It listens on 127.0.0.1 only, so other computers can't connect, and it turns away web pages, but it has no password: any program on this computer can send it commands while it's on, so leave it off when you're not using it.
- **HUD** — live readouts in the corner of the level: frame, TPS, position, velocities, rotation, bot state, CPS and Max CPS, plus debug readouts (game tick, speed, gravity, checkpoints, level time, time warp, random states, action index, touching orbs and more). Touching orbs and Time warp count as cheats while they show. **Outline** puts a black edge around the Chat font's text, for white levels (the Big font has one already).
- **Search** — a box on every page's title line (not in Compact Mode): type noclip, hitborders, a theme's name or an old name like path preview, and the results say where each one lives (Show Trajectory - Macro > Hitboxes). Pick one and the menu opens that page and tab, scrolls to it and outlines it for a moment; a setting under a switch that's off lights up that switch. Ctrl+F jumps to the box, Enter picks the first result, Escape or Back clears it, and what you type never reaches the game or your hotkeys.
- **Layout** (Settings > Look) — **Pages**, the default, is one window with the pages down its side. **Windows** puts a bar across the top of the screen (the search box, a button per page to show or hide its cards, Pages and Close) and every card in a window of its own, tiled into columns. Drag a window by its title bar or collapse it with its arrow; what doesn't fit shows as a title bar until you open it. Where they are comes back after a restart, and **Tile them again** puts them all back. Not on phones.
- **Status bar** — under every page's title: what the bot is doing (recording, playing, calculating, pathfinding, rendering) with the frame, TPS, speed and inputs.
- **Saved macros** — each macro's "..." menu (a right click opens it too) loads, Calculates, renames, deletes or exports it, or moves it to plain .brrr; the list follows the replays folder on its own and tags each macro with the theme it was saved under. **Open folder** is one press away.
- **Hacks** (Hacks page) — Noclip, with a flash when it saves you and a Noclip accuracy readout that can let you die below a percentage you set; Instant Respawn or your own respawn delay (Auto retry); Force Platformer (a cheat); Layout mode (the levels you open with it on show only their gameplay, in plain blue; a cheat); No Mirror, optionally only while recording (a cheat while it applies); Hide attempts and Hide percentage; **Icon hack** (every icon, color, trail, death effect and ship fire yours to pick while it's on; it only changes how you look, so it isn't a cheat, and nothing else unlocks); Input FPS (clicks land on only that many ticks a second); **Macro path** (the loaded macro's path and clicks, drawn in the level: all of it by default, or with **Only up to your best** on only up to a little past the farthest you've gotten with it) and **Practice range** (just its clicks near you), both cheats.
- **Hitboxes** (Macro page) — collision boxes for players, blocks, hazards, orbs and portals, optionally only once you die, with a trail and your own color for each part. Shown while you play, they count as a cheat; shown only once you die, they don't. **Show Trajectory**, right under Show hitboxes, draws lines ahead of the player: green if you hold, red if you let go (a cheat). Player 2 has lines of its own from a dual portal to the solo portal. On Windows the lines follow what Move, Rotate and Follow triggers will move (**Moving objects**, under Show Trajectory, on by default); with dozens of turning groups of solid blocks in a level, that can cost speed.
- **Hitborders** (Macro page, under Hitboxes) — every hitbox grown by the size of yours, so you can think of yourself as a point: what's drawn is exactly the room your center has, worked out from Geometry Dash's own collision rules for your mode, size and gravity right now (both players in dual). Red is where your center dies, blue where your box touches something solid (a block's red core is the only part of it that kills: there, the small box inside your icon touches it), green orbs, pads and portals (ones you've used stay drawn, or hide them); the ground and ceiling too. Your path is a thin white line behind you, half as thick as the outlines, with a dot where you pressed and a ring where you let go; a dot for yourself is optional. The level is darkened under the borders so they stand out (with a darkness slider, or off), only while they show. Overlapping borders share one outline. It's drawn the way NaN GD draws hitborders. Optionally only once you die. Like hitboxes, it counts as a cheat while it shows as you play, and not when it shows only once you die. **Possible positions** (off by default) draws NaN GD's yellow band while a macro plays: where your center could go if one click at a time landed anywhere in its frame window (Calculate's window when the macro has one, otherwise 4 frames either way), with every other click kept where it is, so two clicks off at once can take you outside it. It's an estimate from hidden copies of your player, not the real game; player 1 only, not in platformer yet, and a cheat while it's on.
- **Keybinds** (Settings) — 22 actions on keys of your choosing (with a keyboard; not on iOS): the menu, pause / frame advance, step forward and back, start/stop playback, noclip, safe mode, hitboxes, hitborders, Show Trajectory, the autoclicker, an intentional death, Prevent Death, mirror inputs, RNG lock, Compact Mode, its next and previous tab and more. Click a key, then press the new one; right-click unbinds. A setting you switch by key stays switched after a restart, the same as from its menu switch.
- **Look** (Settings) — text size (0.80x to 2.00x), how solid the menu is (Menu opacity), a cycling accent color, animations on or off (switches slide, accents pulse, the JMF page's sky turns, BrrrBot's snow falls), and **Explicit content** (off by default: see Themes), saved as you change them. **Center the menu** puts the menu back in the middle of the game's window (Pages layout; not on phones, where it fills the screen).
- **Update check** — once a launch, from the main menu, against GucciBot's GitHub releases (Settings, with pre-releases optional). If a check ever fails to finish, it switches itself off.
- **Editor tools** — Macro Buffing (lays a macro's path into the level as objects) and Replace All (swap every object of one id for another, undoable).
- **Compact Mode** — a small window instead of the full tabbed one, so the bot stays usable while you're actually playing (Settings > Look, or a key you bind): Off / Rec / Play, a saved macro to load, its name, Save (which keeps a backup of the old file, as the full menu's does, while backups are on) and Calculate, the tick rate and game speed, Pause and step back / forward while a level is open, and a button back to the full menu. That's its first tab; three more hold the essentials for Calculate, for rendering and for practice. Switch tabs with the arrows at the top of the window, or with Shift+Right and Shift+Left (yours to change), which the game doesn't get while the window shows.
- **BIG BRRRR** — a joke toggle in Settings, with most themes' own song (pick another theme mid-drop and the new one's song takes over). You'll know it when you see it. The themes' songs play with **Explicit content** on; a track in the BIG BRRRR folder plays either way. **Start at the drop** (on by default) starts a theme's song at its drop, and your own song (a track in the BIG BRRRR folder, or a custom theme's own) at the **Start time** you set for it in the card: 0 until you set one, saved for that file (a custom theme keeps it as its **Drop starts at**). Off, every song plays from the start.

---

## Credits

- **Nigelx1** — creator and owner of GucciBot; every idea, every theme, every decision is his call

### Code

- **Claude** — wrote the code and this page. Essentially the whole codebase, not a euphemism.
- **anticroom** — 1.8's Calculate *is* anticroom's analyzer: a Silicate frame-window rewrite, ported in near-verbatim and now the whole feature. Sub-tick CBF recording and the render intro card are anticroom's work too. Before that, GucciBot's first outside pull request — a real 7-fix accuracy pass. Also one of ToastyReplay's own devs.

### Betatesting Team

- **Juice** — designed the frame-window algorithm GucciBot ran on through 1.7 and the marker shapes in 1.8, and his Alignment-Independent method is back as Calculate's suggestion for suspicious clicks; lead co-tester, ran the mod into the ground on purpose finding the bugs nobody else caught
- **DenisGMD** — tests on Windows and Android, on both GD versions, and sent in many bug reports and suggestions
- **dihmaster500** — tester, and asked for auto safe mode with its cheat indicator and for the Disable bot switch; his testing caught safe mode breaking start positions
- **GWDdoS** — optimization help, and the codebase cleanup that got this repo public-ready; also built Astral
- **khoa** — tests on iPhone; sent the crash log behind 2.0.1's Edit-exit crash fix, and screenshots of a Layout mode bug
- **Joel** — tests on Android, and reported Calculate not running there, which led to a fix in 2.0.1
- **Jack** — an admin of Nigel's Discord server
- **Rylan** — an admin of Nigel's Discord server

### Promo Help

- **DashBlaze** — promo help
- **Isaiah** — promo help

### Source code and ideas used

- **Absent** — Absense, another bot built on Silicate. Pathfinder's default engine is Absent's: Absense's pathfinder, with its look-ahead and its model of the level, ported in whole. Replace All, the respawn timer, the black orb autoclicker loop and the Frame Editor's rules are ported from Absense too. Check Macro is rewritten from it, and the assistant server follows its design and took some of its tools
- **Bogdaner09** — when a paid click-indicator mod turned out to be an exit scam, he's the one who started making the same thing free and open source ([github.com/Bogdaner09/mod](https://github.com/Bogdaner09/mod)), and GucciBot's Click Indicators are built around his. Vibecoded by his own admission, so credit's probably owed to whichever model wrote that too
- **ToastexGD** — built ToastyReplay, the project GucciBot actually started as and the reason there is a GucciBot at all. His renderer and FFmpeg pipeline carried this mod for most of its life; rendering now runs on Silicate's
- **C0nscious** — implemented NaN GD's L* precision formula in C++ as [Frame Window Counter](https://github.com/hyper-5/frame-window-counter) (MIT), a mod named after NaN's video series; that implementation is the code that reached GucciBot

---

- **Gucci Mane** — he's the truth. Brrr.

GucciBot is free software under the GNU General Public License v3.0, like Silicate, which it's built on.
