# What GucciBot does on your PC

Everything GucciBot connects to, writes, and reads outside the game, as of version 2.1. This page was written from the source code and then checked against it a second time. The code is public, so you can check it too. If you find something that isn't listed here, please [open an issue](https://github.com/Nigelx1/GucciBot/issues).

## The short version

- **Nothing about you is sent anywhere.** No telemetry, no ads, no account, no license check, no crash upload.
- **It makes one web request of its own:** the update check, once per launch. You can turn it off.
- **It writes only to its own folders,** plus the place you pick for renders.
- **It has no hooks outside the game.** No system-wide keyboard or mouse hook, nothing that starts with Windows, no admin rights.

## What it connects to

| What | When | What the other side gets | How to turn it off |
|---|---|---|---|
| **Update check**: asks GitHub for GucciBot's newest releases (`api.github.com/repos/Nigelx1/GucciBot/releases`) | Once per launch, at the main menu | The name "GucciBot", and your IP address, as with any website. It never downloads or installs anything: if there's a new version, a popup offers to open its page. | Settings > Check for updates |
| **Level downloads**, done by Geometry Dash itself, as if you opened the level | Only while a queue you started runs, for a level that isn't on your PC yet. A program using Assistant Access can start one, or ask for a level, too. | What Geometry Dash always sends | Don't start a queue |
| **Links** | Only when you press one | Your browser opens the page | |

Geode, the mod loader, makes connections of its own: its update check, asking its server about updates for your installed mods when you open the mod list, and a few small tests before the first web request. Those are Geode's, with or without GucciBot.

### Assistant Access

Assistant Access lets an AI assistant or a script on your PC read the game and drive it: press jump, play a macro, run Calculate, take a picture of the game window. **It is off until you turn it on** in Settings.

- It listens on `127.0.0.1:8790`, which only programs on your own PC can reach. Other computers can't.
- It turns away web pages, so a site open in your browser can't use it.
- It has no password. While it's on, any program on your PC can use it. Turn it off when you're done.
- A connected program can also:
  - read your GucciBot settings and, on GD 2.2091, your totals in the game (stats, completed levels, achievements);
  - change a few GucciBot settings for good (the queues, for example), and three of the game's own options: Flip 2-Player Controls, Lock Cursor and Show Cursor In-Game;
  - save screenshots and test files in the save folder;
  - have GucciBot open a macro or an AI network from any folder.

## What it writes

On Windows, `Local AppData` below is `%LOCALAPPDATA%\GeometryDash`, and `the game's folder` is where Geometry Dash is installed. On other platforms Geode picks the matching folders. On iPhone and iPad, Geode's file picker also leaves an empty `temp.file` in the app's temporary folder.

| Folder | What's in it |
|---|---|
| `Local AppData\geode\mods\nigelx1.guccibot` (the save folder) | Your macros (`replays`), the ones you export (`replays\exports`), their Calculate results and paths (`replays\sidecars`), your settings (`saved.json`), renders (`renders`, unless you pick another folder), shared windows (`shares`), themes (`customthemes`), click packs (`clickpacks`), and logs |
| `the game's folder\geode\config\nigelx1.guccibot` | Band sounds and pictures, render presets |
| `Local AppData\geode-persistent\nigelx1.guccibot\libraries` | FFmpeg, the library that makes videos (about 220 MB on Windows). Copied there at the first launch. |
| `the game's folder\geode\mods` and `geode\unzipped\nigelx1.guccibot` | The mod's own file (about 230 MB), and Geode's unpacked copy of it (about 400 MB) |

Good to know:

- **Backups.** Before a macro is saved over, the old one is kept next to it as a `.bak` file (Macro > Saving). Each macro has one.
- **Deleting a macro is final.** It doesn't go to the Recycle Bin. The menu asks first.
- **A render with the same typed name replaces the older video.** Leave the name empty and each video gets a name of its own.
- **Imports are copies.** The file you pick is only read, never changed.
- **A click pack's .zip** that you drop into `clickpacks` is unpacked there when you open the Click sounds page or press Refresh.
- **Exported macros** never have your name in them. Where a format has an author field, it says GucciBot or stays empty.
- **Render presets from other people** can't point GucciBot at another computer or a web address, or carry FFmpeg options that name files. The rest of the preset still loads. One you save yourself holds the render folder you typed, so look at it before you share it.
- **Uninstalling** the mod can leave the save folder and the FFmpeg copy behind. You can delete both by hand. The save folder has your macros in it.

### Before you post a log

GucciBot's logs stay on your PC. Some lines in Geode's log and in `guccibot_videomode.log` hold full folder paths, and on Windows those normally include your Windows user name. Look for it before you post a log in public. The AI data files that Assistant Access can make hold full paths too.

## What it reads

- **Files you pick,** or whose path you type: a macro, a theme, a click pack, a settings file, a font, a sound, a picture or a video. It doesn't look through other folders.
- **From the game:** the names and IDs of the levels saved on your PC, and your attempts, jumps and best percent in the level you're in.
- **Your graphics card's brand,** from one spot in the Windows registry, to pick a video encoder. Only when a render starts with Codec left blank. It never writes to the registry.
- **The clipboard,** when you press Paste. The menu library also reads the clipboard's text once when the game starts. That text isn't shown, saved or sent.
- **Which window is in front,** while the menu is open, so its cursor goes away when you switch to another one.
- **Other mods' switches,** to warn you about ones that break recording (Mega Hack's Practice Bug Fix, for example).

It never reads your Geometry Dash account name, ID or password.

## What it changes in the game

- Like other Geode mods, it changes the running game in memory. The game's files on your disk stay as they are. Settings has a switch that takes GucciBot out of the game without a restart.
- While it records or plays, it pauses Click Between Frames and Superb Input Precision if you have them, and puts them back after. If the game closes in between, it puts them back at the next launch, so if you remove GucciBot before that, turn them back on yourself. With the bot off, it also holds a few clicks back from Click Between Frames until the next tick, because they could crash the game.
- With **auto safe mode** on (it is by default), a run with the bot or a cheat on doesn't count: no completion, no new best, no stats, and nothing is sent. With it off, such a run counts like any other, and a small red dot shows in the corner.
- With **Legit only** on, on GD 2.2091, it turns off the game's own Ignore Damage option if it's on. It doesn't turn it back on.
- Calculate, the Pathfinder and renders can change the game's volume while they run. They put it back after.
- If ToastyReplay Lite, Silicate or Antic's Counter is enabled too, GucciBot stands down for that launch and says so.

## Check that a file is really ours

GitHub builds every release from the public code and signs a record of it. With [GitHub's command line tool](https://cli.github.com), this tells you whether a file you downloaded is one of those builds:

```
gh attestation verify nigelx1.guccibot2208.geode --repo Nigelx1/GucciBot
```

Use the other file's name for `nigelx1.guccibot2209.geode`. It works for files built since 2.1. The FFmpeg files inside come from [guccibot-build-files](https://github.com/Nigelx1/guccibot-build-files), and the build stops if their checksums don't match. They aren't signed by a publisher, so Windows shows none for them.

What GucciBot is built on, with every license, is in [THIRD_PARTY.md](../THIRD_PARTY.md).
