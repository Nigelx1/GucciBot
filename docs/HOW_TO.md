# How to use GucciBot

A quick guide: install it, open it, record and replay a macro, measure your frame windows, let the Pathfinder play, render a video, and fix the usual problems.
Stuck anywhere? Ask in [the Discord](https://discord.gg/m95NUPdbpJ).

This guide is for GucciBot 2.1. Newer things say which version they came in, like **(new in 2.1)**.

**Contents:**
[Install](#1-install) ·
[Open the menu](#2-open-the-menu) ·
[Record a macro](#3-record-and-save-a-macro) ·
[Replay it](#4-replay-a-macro) ·
[Other bots' macros](#5-load-other-bots-macros) ·
[Calculate](#6-calculate-frame-windows) ·
[Pathfinder](#7-let-the-pathfinder-play-a-level) ·
[Render](#8-render-a-video) ·
[Themes](#9-try-a-theme) ·
[Handy tools](#10-handy-tools-while-you-practice) ·
[Safe mode](#11-safe-mode-legit-only-and-switching-guccibot-off) ·
[Setup check](#12-the-setup-check) ·
[Troubleshooting](#13-troubleshooting) ·
[Where to ask](#14-where-to-ask)

---

## 1. Install

You need **Geometry Dash 2.2081** with **[Geode](https://geode-sdk.org/) 5.10.1 or a later 5.x**, or **Geometry Dash 2.2091** with **Geode 6.1.0 or a later Geode 6**.
The release has **two files**, one for each GD version **(new in 2.0)**. Take the one for your game, and keep only that one in your mods folder:

- **GD 2.2081** (Geode 5): `nigelx1.guccibot2208.geode`, for Windows, Mac, iPhone, iPad and Android.
- **GD 2.2091** (Geode 6.1.0 or later): `nigelx1.guccibot2209.geode`, for Windows, Mac, iPhone, iPad and Android **(all but Windows are new in 2.1)**.

**iPhone and iPad on GD 2.2091: new and not tested on a real iPhone yet.** Safe mode doesn't work there yet. Anything the bot does can count as your own progress and be sent to GD's servers.

Not sure which you have? Open Geode's mod list: Geode itself is listed there with its version. Geode 5 means GD 2.2081, Geode 6 means GD 2.2091 (on Geode 6.0.0, update Geode first; [more in the README](../README.md#which-gd-and-geode-do-i-have)). Each file is over 200 MB, because the renderer, the music and the JMF Trainer's video come with it.

### Every platform

1. Install Geode first, using the steps on [geode-sdk.org](https://geode-sdk.org/) for your platform.
2. Download the file for your GD (`nigelx1.guccibot2208.geode` or `nigelx1.guccibot2209.geode`) from the [latest release](https://github.com/Nigelx1/GucciBot/releases/latest).
3. Open the game, then open Geode's mod list.
4. Press the gear for Geode's settings, then **Install From File**, and pick the file. Geode saves it as `nigelx1.guccibot.geode`, whichever file it was.
   Or put the file in Geode's mods folder yourself: **Open Mods Folder** is in the same place. Delete any older GucciBot file there first.
5. If GucciBot is already installed, Geode asks whether to replace it. Press **Replace** to update.
   **But if Geode first says the mod "can not be installed"**, either you picked the other GD's file, or your Geode is too old (the 2209 file needs Geode 6.1.0 or later). Press **OK**, then **Cancel** on the next box, and take the other file or update Geode. **Replace** there would delete your working GucciBot and put in one that won't load.
6. Restart the game.

### Where the mods folder is

The **Open Mods Folder** button always finds it. By hand:

| Platform | Mods folder |
|---|---|
| **Windows** (Steam) | In Steam, right-click Geometry Dash > Manage > Browse local files. Then open `geode\mods`. |
| **Mac** (Steam) | Inside the game's app: `~/Library/Application Support/Steam/steamapps/common/Geometry Dash/Geometry Dash.app/Contents/geode/mods` (right-click the app > Show Package Contents). |
| **Android** | `Android/media/com.geode.launcher/game/geode/mods` (Geode's launcher) |
| **iPhone / iPad** | Use **Install From File**; the folder depends on how Geode is installed. |

### How well each platform is tested

- **Windows** is home and gets the most testing, on both GD versions.
- **Mac, Android, iPhone and iPad on GD 2.2091** are experimental: as far as we know, nobody has run them on a real Mac or phone yet **(new in 2.1)**. Safe mode doesn't work on iPhone and iPad there yet.
- **Android** on GD 2.2081 has run on a phone.
- **Mac, iPhone and iPad** on GD 2.2081 have had little testing. The Mac build runs on Apple silicon and on Intel Macs **(new in 2.0)**; nobody has tried it on an Intel Mac yet.
- **Rendering and Video Mode** work on Windows and Mac **(Mac is new in 2.0, and not tried on a Mac yet)**. They don't work on phones yet.
- **The Pathfinder** runs everywhere **(new in 2.0)**, but it's at its best on Windows. Off Windows it can't see what move and rotate triggers will do next, so levels that use them fail more often. The page says so. It hasn't been tried on a Mac or a phone yet. On Windows it runs on both GD versions **(new in 2.1)**.
- **Still Windows only:** tick rates under 162 TPS, High TPS precision, and the Pathfinder's **Rotate triggers (experimental)** switch.

---

## 2. Open the menu

| Platform | How |
|---|---|
| **Windows** | Press **Left Alt**. |
| **Mac** | Press **Option**, or pause a level and press the **GucciBot** button. |
| **iPhone, iPad, Android** | Pause a level and press the **GucciBot** button in the bottom-right corner of the pause menu. |

- The pause-menu button shows the GucciBot logo, an iced cone **(new in 2.0)**.
- To change the key on Windows or Mac: **Settings > Keybinds > Open the menu**. Click the key, then press the new one. On Windows, right-click puts **Left Alt** back. On a Mac it unbinds the key, and the pause menu's button still opens the menu.
- The first time you start the game with GucciBot, a message says how to open the menu **(new in 2.1)**.
- The pages are down the left side: **Macro, Hacks, Macro Tools, Calculate, JMF Trainer, Trainer, Pathfinder, Render, Click sounds, Themes, Settings, Credits**.

![The GucciBot menu open on the Macro page](images/howto/menu.png)
*The menu, open on the Macro page. The pages are down the left side, and the search box is at the top right.*

### Search the menu (new in 2.0)

Every page has a **Search the menu** box at the end of its title line.

1. Click the box (or press **Ctrl+F** on a keyboard).
2. Type what you want, like `noclip`, `hitboxes` or a theme's name. Old names work too, like `path preview`.
3. Click a result (or press **Enter** for the first one). The menu jumps to that setting and outlines it for a moment.

**Escape** clears the box. While you type in it, your keys don't reach the game or your hotkeys.

### Two ways to lay out the menu (new in 2.0)

**Settings > Look > Layout** has two choices:

- **Pages** (the default): one page at a time, as in the picture above. Dragged it off to one side? **Center the menu**, under Layout, puts it back in the middle of the game's window.
- **Windows**: a bar across the top (the search box, a button for each page, **Pages** and **Close**), and every card of the pages you pick in a window of its own. Drag a window by its title bar, and collapse it with its arrow. Where you put them is remembered. **Tile them again** puts them back in neat columns.

Phones always use Pages, because the windows need a mouse.

### Compact Mode

Want a small window instead of the whole menu? Switch on **Settings > Look > Compact mode** (or bind a key to **Compact mode** in Settings > Keybinds).

Compact Mode has the things you use most. Since 2.1 it has four tabs, each a short list of its own.

**Macro** is the first one:

- **Mode** (Off, Rec, Play) and **Load a saved macro**
- the macro's **Name**, **Save** and **Calculate**
- **Tick rate** and **Game speed**
- **Show hitboxes** and **Show Trajectory**
- **Pause** (or **Resume**) and the **<** and **>** step buttons

The other three are **new in 2.1**:

- **Calculate**: start a run, see how far it is, cancel it, or continue one that stopped. Then **Show windows**, **Play sounds**, **Sub-tick (CBF)** (Count sub-tick windows, on the Calculate page) and the Pause and step buttons.
- **Render**: start and stop a render, the video's **Width**, **Height** and **FPS**, its **File name**, and **Include audio**.
- **Practice**: **Game speed**, **Noclip**, **Instant respawn**, **Practice range**, **Macro path** and **Click Indicators**.

To change tabs, press the arrows at the top of the window, or **Shift+Right** and **Shift+Left** on a keyboard. While the small window shows, those two go to the tabs and not to the game, so your player doesn't move in a platformer. To pick other keys, go to **Settings > Keybinds** and click the one next to **Next compact tab** or **Previous compact tab**. Then press the new key, on its own or with Shift held.

**Full menu**, at the bottom of every tab, goes back to the whole menu, on the page that goes with the tab (Hacks for Practice). Compact Mode opens on the tab you last used, and it has no search box.

![Compact Mode's four tabs](images/howto/compact.png)
*Compact Mode: the quick controls in one small window, on each of its four tabs.*

---

## 3. Record and save a macro

A macro is a recording of your inputs, tick by tick. GucciBot plays it back exactly.

1. Open a level.
2. Open the menu and go to the **Macro** page.
3. In the **Macro** card, set **Mode** to **Record**.
4. Close the menu, restart the level and play it.
5. When you're done, open the menu, type a name in **Name** and press **Save**. A note under the buttons says **Saved**, or why it couldn't save.

- A name can't have `\ / : * ? " < > |` in it. Letters of any language work **(new in 2.1)**: the file gets its real name. The menu shows Western European, Polish, Czech, Turkish, Romanian, Greek and Cyrillic letters; others, like Japanese, still draw as ?.
- **Practice mode works too.** Checkpoints are saved whole, so a macro recorded through respawns plays back like one recorded straight through.
- **Fix a mistake without starting over (new in 2.0):** while the macro plays, switch **Mode** to **Record** at the spot you want to change. Recording carries on from there, and the rest of the macro is cut. **Save** then saves over that macro, as it does after any change to a macro you loaded.
- **When the name is taken (new in 2.0):** if another macro already has the name in **Name** (say you recorded from **Off** and the last macro's name was still there), **Save** asks first: **Replace** it (it's backed up first if that's on), **Save as "name 2"** to keep both, or **Cancel**. An autosave can't ask, so it keeps both: it saves as "name 2" and says so.
- **Autosave:** the **Saving** card on the same page has **Autosave at the level's end** and **Autosave on a timer**. **Back up a macro before overwriting it** is on by default.
- Your macros are saved with your theme's file ending (`.brrr` for the GucciBot theme). The **Saved macros** list shows which theme each one was saved under.

![The Macro card with Mode, Name, Save and Calculate](images/howto/macro.png)
*The Macro card: set Mode, type a Name, press Save.*

---

## 4. Replay a macro

1. Open the level the macro was made on.
2. On the **Macro** page, find your macro in **Saved macros** and click its name. That loads it and sets **Mode** to **Play**. (The **search** box above the list filters it.)
3. Restart the level. The macro plays.

- **Block inputs during playback** (in the **Recording and playback** card, on by default) means only the macro presses buttons. Switch it off if you want your own clicks to reach the game too.
- **Check macro** (in **Saved macros**) lists anything that would make playback go wrong.
- The **...** button on a macro's row has **Load**, **Calculate**, **Rename**, **Delete** and more.
- To edit a macro click by click: **Macro Tools > Frame Editor**. Edits stay in memory until you press **Save** on the Macro page.
- To join two attempts at one level: **Macro Tools > Merge**, with **Keep B's frame numbers** on. Pick the frame where the second macro takes over **(new in 2.1)**.
- **An older macro that breaks only on the first attempt:** let it play once all the way on a later attempt. GucciBot then knows how that recording started and plays it right from then on. New recordings know it from the start **(new in 2.1)**.
- **Tick rate changes inside a macro** start on the right tick now **(new in 2.1)**. A macro you timed by hand around the old, late change plays slightly differently, so check it once.
- A hotkey can start and stop playback: **Settings > Keybinds > Start / stop playback**.

---

## 5. Load other bots' macros

GucciBot reads 27 formats: GDR and GDR2, Silicate `.slc`, TcBot, ToastyReplay `.ttr3`, yBot, xdBot, Mega Hack, Echo, GucciBot 1.x's old `.brrr`, and more. The full list is in [about.md](../about.md#other-bots-macros).

Go to **Macro > Saved macros**, to the part called **From other bots**. Then either:

**Import one file from anywhere**
1. Press **Import a macro** and pick the file.
2. GucciBot converts it right away and loads it, and it shows in **Saved macros**. Play it like any other macro. (While you're recording, while the macro you have open isn't saved yet, or while Calculate or the Pathfinder runs, it isn't loaded: click its name in **Saved macros** after.)

The file you picked stays where it was. A dated copy is kept in `replays/imported`. **Import a macro** also takes GucciBot macros, and the `.zip` that **Share my windows** saves (see section 6) **(new in 2.0)**.

**Or convert files in the replays folder**
1. Press **Open folder** (at the top of **Saved macros**) and copy the files into the replays folder that opens.
2. Each file shows under **From other bots** with its format and a **Convert** button. (If one doesn't show, press **Refresh**.)
3. Press **Convert** (or **Convert all**). The converted macro shows in the list.

After converting, the original moves to `replays/converted`, so it isn't offered again. An old `.brrr` is renamed to `.brrr.1x` instead.

- If a converted macro dies early, set **Shift frames** one frame either way, and convert it again.
- **Imported a macro with tick rate changes before 2.1** (from Silicate, yBot or TcBot, for example)? Import the original file again, or its changes play one tick early. The menu reminds you once if it came in through **Import a macro** and wasn't changed since. There's no reminder for one made with **Convert**: put the original from `replays/converted` back in the replays folder and convert it again.

![The From other bots part of Saved macros](images/howto/convert.png)
*Saved macros > From other bots, with Import a macro, Convert and Shift frames.*

---

## 6. Calculate (frame windows)

Calculate measures, for every input in the loaded macro, how many frames you had: how far the click could move and still pass. It measures against the real game engine, not a guess. It runs on anticroom's Silicate analyzer. The whole frame-window trend started with NaN GD.

### Run it

1. Open the macro's level and load the macro by clicking its name in **Saved macros** (that also sets **Mode** to **Play**, which Calculate needs).
2. Go to the **Calculate** page and press **Calculate** (or press **Calculate** on the Macro page, or in Compact Mode).
3. Wait for the bar to finish. A long level can take a while; **Cancel** stops it.

- Calculate silences the game while it runs and gives your volumes back when it finishes.
- **Presets**, on the same page, set how windows are counted in one press, and ask first **(new in 2.1)**. **Speed** finds the same tight windows in about half the time. Anything over 10 frames just shows as 11+ (with bands that go further, the count stops right past the last one: 13+ for bands that end at 12), and suspicious clicks get no suggestion. A window with a gap in it smaller than a frame can come out a little wider than in the normal count. **Accuracy** runs longer tests and finer sub-tick windows for final numbers, and takes several times as long. **Nigel's** is how Nigel has it, his look and bells included. **Defaults** goes back to the normal count and leaves your look alone.
- Calculate never changes your macro **(new in 2.1)**. If the macro itself dies during a run, the card says which clicks can be wrong and what to try.
- If a run stopped partway (you canceled, left the level, or the game closed), press **Continue from where it stopped** to count only what's left **(new in 2.0)**. Every window already counted is kept.
- Mods that step frames themselves throw the numbers off. Calculate says so when it finds one.

### Read the windows

1. Set **Mode** to **Play** and restart the level.
2. As the macro plays, a marker shows up over each input once the player reaches it: a ring colored by the window's size, with the number of frames next to it.
3. The top-left corner counts how many inputs of each size you've passed. The top right shows the last input's window in milliseconds.

- The windows only show while a macro plays.
- Only windows of **10 frames or less** get a marker (that's where the color bands stop), so an easy level may show just a few.
- Letting go gets a window of its own where it's a timing: in wave and robot, in ship and swing, and in every gamemode when it ends a dash orb **(new in 2.1)**. Other cube, ball, UFO and spider releases get one only with **All releases** on. The switches are on the **Measurement** card, under **Releases**. A level with dash orbs gets more windows than in 2.0.2 because of it, so its counts and L* can go up. For the old count, switch **Dash orb releases** off.
- **Clicks that depend on the one before:** the **Joint setup sweep** tests such clicks together and shows the real range ("Can be from 5 to 11"). With **Across releases** on (off by default) it works in cube, ball, UFO and spider too, not only in platformer **(new in 2.1)**.
- **Calculate > Overlay** changes how the markers look (**Default Look** draws them the way NaN GD's videos do; it's off until you turn it on), and **Bands** sets the colors for each window size.
- While **Default Look** is on, the markers use NaN GD's colors and legend instead of your bands, so changing a band asks whether to turn Default Look off (once per launch) **(new in 2.0.2)**.

![Frame-window markers in a level](images/howto/windows.png)
*Stereo Madness, played back after Calculate. The green ring is a click with a 5-frame window; the counts are at the top left, and that window in milliseconds at the top right.*

- **Copy info** copies the precision and window breakdown, in the format NaN uses in video descriptions.
- **Precision (L\*)** shows the L* number (NaN GD's formula).
- **Windows by hand** lets you type any input's window yourself. At the top of its **Every input** table, **Set every window to [x] frames** gives every input the same window in one press **(new in 2.0)**, leaving out the releases Calculate doesn't count **(new in 2.0.2)**. It takes decimals too: 1.5 gives every input a sub-tick window, the same as typing 1.5 into each row **(new in 2.0.2)**. **Clear** on a row puts Calculate's own count back.
- **Suspicious clicks:** for a click whose count looks off, Calculate also gives its own suggestion ("my suggestion is x frames"). **Use my suggestion** in **Windows by hand** takes it, and the **Frame Editor** flags those clicks.

### Share them (new in 2.0)

1. After a Calculate run, press **Share my windows** (next to **Copy info** on the **Calculate** card).
2. GucciBot saves two files in the `shares` folder (in GucciBot's save folder), named after the level and the date, in your theme's colors:
   - a **picture** of your windows (the level, the macro, how many inputs had each window, the 8 tightest ones and the L* score), for Discord or YouTube;
   - a **.zip** with the macro and its windows.
3. Send both. Anyone with GucciBot can open the `.zip` with **Macro > Saved macros > Import a macro** and see the same windows. It never replaces one of their own macros.

If the macro has changes you haven't saved, you get the picture only, and the card says why. Save first to get the `.zip` too.

![The picture Share my windows saves](images/howto/share.png)
*The picture Share my windows saved for the Pathfinder's Stereo Madness macro (section 7).*

![The Calculate card after a run](images/howto/calculate.png)
*The Calculate card after a run, with Copy info and Share my windows.*

### Share your settings (new in 2.0.2)

The **Import and export** card on the **Calculate** page takes the settings on the page, bands included:

- **Copy settings** puts them on the clipboard as text, to paste in Discord. **Paste settings** reads that text back.
- **Export to file** saves them in the `calculate settings` folder (in GucciBot's save folder). **Import from file** reads a file like that back, and a `message.txt` from Discord too.
- Paste and Import say how many settings would change and ask first. Your own band sounds and pictures aren't in the text: share them as a sound pack (**Bands > Export pack**). An imported band keeps its sound or picture only when it's the right kind of file (an ogg, mp3 or wav for a sound, a png or jpg for a picture) in GucciBot's `bands/` folder, or a band sound that comes with the mod (a bell, the short Brrr clip that **All Brrr** sets, `fw_default.mp3`, or a window's clip; never the BIG BRRRR songs) named exactly as the mod names it; anything else is left out.
- The speed and debug settings under **Advanced** aren't in the text: each device keeps its own.

A Calculate run counts as a cheat (see section 11). Frame windows alone don't decide how hard a level is.

---

## 7. Let the Pathfinder play a level

The Pathfinder finds its own way through a level. It tries moves in a copy of the game's physics, backs up when one dies, and keeps the clicks that work. It doesn't need a macro.

1. Open the level.
2. Go to the **Pathfinder** page.
3. Set **Engine** to **Search** (that's the default), and the **Search** row under it to **Absense** (also the default).
4. Press **Start**, right under them.
5. Watch. The game's sound is off while it runs **(new in 2.1)**, and it pauses now and then while it thinks. When it beats the level, it saves the macro and says **Macro saved as "..."**, on the page too. It's named after the level. **Mode** goes back to what it was before the run, so to replay it or run Calculate on it, click its name in **Saved macros** first (section 4).

**Tip:** empty the **Name** box on the Macro page before you press Start. If a name is in it, the Pathfinder saves over that macro instead (a backup of the old one is kept by default).

In a test on Stereo Madness it took about 2 minutes. Harder levels can take much longer.

- **Show the search** (on by default) draws what it's trying while the game waits: faint lines for the paths it tries, a red dot where one dies, the best one so far brighter, and a line in the corner saying how it's going **(new in 2.0)**. It doesn't change what the search decides.
- A run that makes 300 decisions in a row without getting any further stops and says where. It counts the search's own work, not time, so whether a run stops depends much less on how fast or busy your PC is (not entirely: an hour on the clock without getting further also stops a run, and a few spots don't always go the same way from run to run). On a hard spot giving up can take 20 minutes or more, so in a queue a level the search can't beat often uses up its whole time limit. Before a stuck run stops, it tries a backup plan once: it looks again from where it's stuck, this time also pressing the orbs its copies of the player pass, and keeps the presses that get it further **(new in 2.0)**.
- **Remember solutions** (off by default) lets it reuse what got past a spot last time.
- **Rotate triggers (experimental)** (off by default, Windows only) makes its copy of the game turn rotating blocks the way the game does. On some levels that makes the search slower, so it's off **(new in 2.0)**.
- The **AI** engine is an early AI: a small network, trained on human play, decides each click. It comes with the mod, so its **Start** works, but it's weak and beats very few levels. **Practice** (on by default) keeps it trying a level: after each death it changes the decision most likely to be the mistake and tries again from just before it. With **Practice** off it plays alone, and each time it gets further it trains its network on that run (self-training: slow, one level at a time). When it beats the level, the run is saved in **Saved macros** as **"AI - Level name"**, and when a run stops without beating it, its furthest attempt is saved as **"AI - Level name furthest"** (a number is added if that name is taken). To get a level done, use **Search**.
- **AI base** (with **Engine** on **AI**) picks which AI a run starts from **(new in 2.1)**: the built-in one (the default), this level's self-trained one, your own, or one you imported. A level's self-trained AI is only replaced by a run that got further, or that started from it. **Export** saves a trained AI as a file you can send, and **Import** adds one somebody sent you. A broken file, or one made for another version, is refused with the reason. **Delete** removes the picked one from the list, for good.

How good is it? In Claude's test runs it beat all 22 of RobTop's main levels from scratch, Geometrical Dominator included (Deadlocked on an online copy of it, because RobTop's own needs 30 secret coins the test saves don't have), plus The Nightmare, Bloodbath, Slaughterhouse, GRIEF, Forest Temple and Stalemate. It can't beat everything yet: LIMBO, ORBIT and Heliopolis are still out of reach. A Pathfinder run counts as a cheat.

### Queue: leave it running on a list of levels (new in 2.0)

Juice's idea: give it a list of levels, leave your PC on, and come back to macros. The **Queue** card is under the Pathfinder card (Windows only for now; elsewhere the card says it isn't available yet).

1. Paste level IDs into **Level IDs**: online IDs, or 1 to 22 for RobTop's levels, split by spaces, commas or lines. Press **Add to the queue**.
2. Set **Time per level** (30 minutes by default) and leave **Count frame windows when beaten** on if you want Calculate to count each win.
3. Press **Start**. For each level it downloads it if you don't have it (the way the game does when you open a level), opens it, and lets the Pathfinder's search play it from the start. A win is saved as **"Level name (ID)"**. Otherwise the furthest it got is saved as **"Level name (ID) furthest"**. A name that's taken gets a number (**"Level name (ID) 2"**), so a rerun never replaces an earlier macro. With counting on, Calculate then counts the win's windows and saves them with it.
4. The table shows each level's result (beaten, or the best %), the time it took, the macro's name and the windows it counted (with L*). Hover a row to see why a level failed. A level that doesn't download is marked and skipped.

It always uses the search (**Search**, Absense), whatever **Engine** says. Safe mode is on from Start until the queue ends; if a level is still open then, it stays on until you leave that level. **Legit only** keeps a queue from starting. If a macro in memory isn't saved, Start asks first (**Start anyway**), since the queue replaces it. If the game closes mid-queue, the results are kept, and next time the card asks **Continue the queue (3 left)?** After a crash, the level that was running gets one more try; a second crash on it marks it failed. Closing the game normally doesn't count as a try.

The **Calculate** page has a queue too: tick saved macros, press **Add the ticked**, then **Start**. Each macro's level is opened (found by the "(ID)" in its name when that level is the one the macro was recorded on, otherwise by the level name it was recorded on), Calculate counts it, and the windows are saved with the macro. A macro whose level isn't on your PC is skipped, with the reason.

---

## 8. Render a video

Render records gameplay straight to a video file. No screen recorder needed. It works on **Windows and Mac**, not on phones yet. (Mac is new in 2.0 and hasn't been tried on a Mac yet.)

1. Load a macro, set **Mode** to **Play**, and open the level.
2. Go to the **Render** page.
3. Press **Start from the beginning** (or **Start** to begin where you are).
   Not in a level yet? **Render the next level I open** waits for one.
4. Press **Stop** when you want it to end. With **Seconds after the end** set, it also stops by itself a few seconds after the level ends.

**The Showcase preset:** under **Presets**, **Showcase: 8K60 lossless** sets everything up in one press: 7680x4320 at 60 FPS, lossless RGB x264 (libx264rgb, rgb24), so every pixel is exactly what the game drew, FLAC audio with the music at 100% and the game's sounds off (the level's own trigger sounds stay), no fades, in an .mp4 file. It's slow, and the files are big. Some players, Windows' own among them, may not play it; VLC does.

**The Basic preset:** **Basic: 1080p60** sets up an everyday render: 1920x1080 at 60 FPS, x264 with the bitrate at 0 (x264 picks the quality), AAC audio, no fades, in an .mp4 file.

- **Save the current settings** under a name to make your own preset, and **Load** it later.
- **Output > Folder** picks where the video goes. Blank uses the default folder. A blank **File name** always gets a free one. A name you type replaces an older video with that name.
- **Closing the game during a render** finishes the video first, so what was rendered so far can be played **(new in 2.1)**. It never waits longer than a minute, so a slow encoder can lose its last frames.
- The **Video**, **Audio**, **Timing** and **Intro card** cards hold the rest. Every line of the intro card can be changed **(new in 2.0)**.
- If it says **FFmpeg isn't loaded**, the start buttons are grayed out. Restart the game: it puts the files back. **Open the FFmpeg folder** shows where they belong.

![The Render page](images/howto/render.png)
*The Render page in a level, with Start, Start from the beginning, and the Showcase preset below.*

---

## 9. Try a theme

GucciBot comes with 24 themes, and you can make your own.

1. Go to the **Themes** page.
2. Click a theme to use it. The whole menu changes at once.

- A theme also sets the file ending your new macros save with (for example `.brrr` for GucciBot). Macros saved under another theme still show in **Saved macros**, tagged with that theme's name.
- **New custom theme** makes your own: colors, corners, snow, its own music and more.
- **Share a theme (new in 2.1):** under **Your themes**, **Copy** puts one of yours on the clipboard as text. **Paste** reads such a text, and **Import from file** a theme's file. Both open it in the editor, so you see it before you save it. A theme's own song isn't in the text: send the .mp3 along. (**Copy** and **Paste** haven't been tested yet.)
- **Settings > Look** has **Text size** (0.80x to 2.00x; past 1.40x the menu, its windows and the boxes over the level grow with the text), **Cycle the accent color** and **Animations** (switch it off to keep the menu still).
- **Explicit content (new in 2.0):** some themes come with songs that have explicit lyrics, plus jokes and quotes to match. All of it stays off until you turn on **Settings > Look > Explicit content**. It's suggestive lyrics and material, nothing graphic. While it's off, **BIG BRRRR** (Settings) plays only a track you added yourself: one in the BIG BRRRR folder, or a custom theme's own.
- **BIG BRRRR** (Settings) plays the theme's song from its drop. Your own song (a track in the BIG BRRRR folder, or a custom theme's own) starts from its beginning; to start it later, set its **Start time** in the BIG BRRRR card. Switch **Start at the drop** off to play every song from its start.
- **GBot** is a disguise **(new in 2.0)**: it takes the Themes page out of the menu. To switch back, pick another theme in **Settings > Look > Theme**.

---

## 10. Handy tools while you practice

All on the **Macro** page:

- **Show hitboxes** (the **Hitboxes** card) draws the collision boxes. **Show Trajectory**, in the same card, draws lines ahead of you: green if you hold, red if you let go. In a dual, player 2 gets lines too, from the dual portal to the solo portal **(new in 2.1)**.
  - On Windows the lines know what Move, Rotate and Follow triggers will move **(Rotate and Follow are new in 2.1)**. On a Mac or a phone, moving objects are drawn going straight on.
  - If the game slows down in a level with dozens of turning groups of solid blocks, switch off **Moving objects**, right under **Show Trajectory** (it's there while Show Trajectory is on, and on by default since 2.1).
- **Hitborders** (new in 2.0) grows every hitbox by the size of yours, so you can think of yourself as a point. Red is where your center dies.
- **Frame stepper:** pause and move one tick at a time. On a keyboard: **V** pauses, **C** steps one frame (change them in Settings > Keybinds).
- **Speed:** **Tick rate** and **Game speed**. Type a value or use **-** and **+**.

Hitboxes, Show Trajectory and Hitborders while you play count as cheats.

On other pages:

- **Layout mode** (Hacks) shows only the gameplay of the levels you open, in plain blue, with blocks and orbs the creator hid **(finished in 2.1)**. Switch it before you open the level. It counts as a cheat.
- **HUD** (Hacks) shows the frame, TPS, CPS and more in a corner. On a white level, switch on **Outline** for a black edge around the text **(new in 2.1)**. It's there for the **Chat** font; the **Big** font has a black edge already.
- **Click sounds** has a click pack built in. **Import a .zip** adds one you downloaded, and packs made for other bots usually work **(new in 2.1)**.

---

## 11. Safe mode, Legit only, and switching GucciBot off

**Auto safe mode** is on by default. While a cheat is on, a run doesn't count: no completion, no new best, nothing sent to the servers.

- Cheats include a macro playing or recording, noclip, speedhack, hitboxes while you play, Calculate, the Pathfinder and Click Indicators.
- An attempt counts as cheated even if you only switched frame advance on and off, or only looked at Show Trajectory, hitboxes or hitborders from the pause menu **(new in 2.1)**.
- **On Mac and Android with GD 2.2091,** safe mode works as on Windows, with two differences for now **(new in 2.1)**. If the bot or a cheat was on in a platformer level, your checkpoints from that visit aren't saved; leave the level and open it again, and new ones save as usual. And your deaths are never sent to GD's servers, cheat or not.
- **On iPhone and iPad with GD 2.2091, safe mode doesn't work yet.** Anything the bot does can count as your own progress and be sent to GD's servers.
- **Settings > Safe mode** has **Auto safe mode** and **Green dot when clean** (a green dot in the top-left corner while no cheat is on).
- If you turn **Auto safe mode** off, a **red dot** shows in the top-left corner while a cheat is on (or was, this attempt). The run counts then, and the dot shows it was cheated.
- The level's end screen shows the red dot whenever a cheat was on in that attempt, whatever safe mode did **(new in 2.0)**.
- **Your own editor levels:** a run under safe mode never verifies the level, and the end screen says so instead of "Level Verified!". With safe mode off, a run verifies the level as GD does, cheats and the bot included.
- **Hacks > Gameplay > Safe mode** makes no run count at all, cheat or not.

**Legit only (new in 2.0):** **Hacks > Gameplay > Legit only** turns off everything that counts as a cheat, at once, and keeps it off. Macros can't play or record while it's on, and buttons like Calculate and the Pathfinder's Start are grayed out. Turn it off and your settings come back as they were.

**Take GucciBot out of the game:** on the **Settings** page, the first card is called **GucciBot**. Switch **GucciBot** off, and the game runs as if GucciBot weren't installed, with no restart. Switch it back on the same way.

![The Safe mode card in Settings](images/howto/safemode.png)
*Settings > Safe mode. Auto safe mode is on by default; it's switched off in this picture.*

---

## 12. The setup check

Some settings and mods break recording and playback. GucciBot checks for them each launch.

- If it finds one, a **Heads Up** popup lists each problem and how to fix it.
- When you start recording or playing, you get a short **Heads up** note. The full list is in the **Heads up** card at the top of the **Macro** page (you can see one in the first picture of this guide).

What it looks for:

- The game's own **Auto-Checkpoints** option (pause a level, open the settings, turn it off).
- **Mega Hack's Practice Bug Fix**, or another mod that hooks the game's checkpoints. GucciBot has its own practice fix, and two of them fight. If a mod is named that has no practice fix, press **It's fine**. **Warn again** brings the warning back.
- **Frame Extrapolation** in Mega Hack or QOLMod.
- **Another bot running.** Two bots fight over your inputs.
- **A second GucciBot file in the mods folder (new in 2.0).** It says which one to delete.

---

## 13. Troubleshooting

### "Unable to read entry (code -3)"
This is Geode saying it can't unpack the file. Usually the download is damaged (it didn't finish, or got cut off).
1. Delete the GucciBot file from the mods folder (`nigelx1.guccibot.geode`, or `nigelx1.guccibot2208.geode` / `nigelx1.guccibot2209.geode` if you put it there yourself).
2. Download the file for your GD again from the [release page](https://github.com/Nigelx1/GucciBot/releases/latest). It should be over 200 MB.
3. Install it again and restart.

### "GucciBot Is Standing Down"
GucciBot can't run alongside **ToastyReplay Lite**, **Silicate** or **Antic's Counter** (Antic's Counter is new in 2.0). While one is enabled, GucciBot leaves the game alone for that launch and says which one.
1. Open Geode's mod list.
2. Turn the other mod off (or uninstall it).
3. Restart the game.

### Geode lists a second GucciBot as invalid
Geode loads one copy of a mod and marks any other copy invalid. This happens when an old file is still in the mods folder, or when both the 2208 and the 2209 file are in it.
1. Open the mods folder.
2. Keep the newest GucciBot file for your GD and delete the rest.
3. Restart the game.

In 2.0 the setup check names the file for you.

### Nothing happens when I press the key
- Check **Settings > Keybinds > Open the menu**.
- On a Mac, use the **GucciBot** button in the pause menu.
- On iPhone and iPad no key reaches GucciBot: always use the pause-menu button.
- If the stand-down popup showed at launch, see above.

### A button is grayed out
- **Save** needs a recording and a name. The line under it says which one is missing.
- **Calculate** needs a level open, a macro loaded and **Mode** set to **Play**.
- The **Pathfinder's Start** needs a level open.
- Under **Legit only**, everything that counts as a cheat is grayed out.
- While **Calculate** runs, the settings that decide how windows are counted are grayed out until it's done, so every click is counted the same way **(new in 2.1)**.

### Where the logs are
Bug reports go much faster with these.
- **Geode's log:** the `geode/logs` folder inside the game's folder (next to `geode/mods`).
- **Crash reports:** Geode shows a crash report after a crash. Attach it.
- **GucciBot's own logs (Windows):** `%LOCALAPPDATA%\GeometryDash\geode\mods\nigelx1.guccibot\` (files like `guccibot_fw.log`). Each launch starts them fresh and keeps the launch before as `.old.log` **(new in 2.0)**. Your macros are in the `replays` folder there.
- **Settings > Diagnostics (new in 2.0)** shows what GucciBot's startup self-check found: a pass or fail mark, what each failed check found, and the full list.

---

## 14. Where to ask

- **Questions and setup help:** [Nigel's Neighborhood on Discord](https://discord.gg/m95NUPdbpJ).
- **Bugs:** [open a GitHub issue](https://github.com/Nigelx1/GucciBot/issues/new/choose). Say what you were doing, and attach Geode's crash report or log.
- Every feature and setting is listed in [about.md](../about.md) and on [guccibot.net](https://guccibot.net).

GucciBot is made by Nigelx1, and Claude (Anthropic) wrote essentially all of its code. The full credits are on the in-game **Credits** page, in [README.md](../README.md#credits) and in [about.md](../about.md).
