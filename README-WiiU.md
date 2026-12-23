# Kronos Wii U: a Sega Saturn emulator

A native Wii U port of **Kronos**, the most recently updated fork of Yabause.

NOTICE: this is an experimental build, not a release. The 3D games tested run at 60 to 94 percent of full speed,
so their sound stutters. It is a test bed for performance and usability work on the Wii U.

This project only exists because of the work of the Kronos and Yabause developers and everyone before them, the
libretro project, the CafeGLSL shader compiler, the wut toolchain and the Wii U homebrew community.

**Version Exp3** (based on Kronos 2.7.0, upstream commit `e21fe2f98`).

See: AI / Claude Disclosure below

## Status as of Exp3

Games boot and most major glitches are fixed. 60 to 94 % of full speed in the 3 measured games (Exp2: 56 to 91 %,
Exp1: 48 to 61 %);
see [benches](wiiu/BENCHES-WiiU.md). What changed: [build notes](wiiu/BUILD-NOTES-WiiU.md).

See also:

- [Known issues](wiiu/KNOWN-ISSUES-WiiU.md)
- [Build notes](wiiu/BUILD-NOTES-WiiU.md)
- [Benches](wiiu/BENCHES-WiiU.md)

## Installing

Requires a Wii U running the Aroma homebrew environment, your own Saturn BIOS and your own games.

1. Copy `kronos_player.wuhb` to `sd:/wiiu/apps/kronos/`.
2. Put the Saturn BIOS in `sd:/wiiu/kronos/system/`, named `mpr-17933.bin` or `saturn_bios.bin`.
3. Put your games in `sd:/wiiu/kronos/games/`: `.cue` with its track files, `.chd` or `.iso`. One folder per game is
   fine (one level deep).
4. Launch **Kronos Exp3** from the Wii U Menu and pick a game.

Files under `sd:/wiiu/kronos/` (the app creates all but the first two):

| Path | Contents |
|---|---|
| `system/` | the Saturn BIOS |
| `games/` | your games |
| `saves/kronos/saturn/<game>.ram` | the games' own saves (backup RAM) |
| `states/` | save states: `<game>.state1` to `.state4` (plus `.cart` for RAM-cartridge games) |
| `scenes/` | recorded scenes |
| `settings.txt`, `gamecfg/<game>.txt`, `last.txt` | settings, written by the menus |

Backup RAM is written to the card shortly after a game saves, when the pause menu opens and when the game closes;
each write goes to a new file first, so a power cut keeps the older save.

## Settings

Per game: press X on a game in the list. Used the next time the game starts.

| Setting | Values | Effect |
|---|---|---|
| Cartridge | Auto, None, 1 MB RAM cartridge, 4 MB RAM cartridge | Auto takes the cartridge from Kronos's game list (Marvel Super Heroes vs. Street Fighter, X-Men vs. Street Fighter and others get their RAM cartridge) |
| Timing | Auto, Fast, Accurate (64), Exact (lockstep) | how often the two SH-2 CPUs take turns, below |

Timing:

- **Auto** (default): Fast for NiGHTS, Contra, Sonic R and Marvel Super Heroes vs. Street Fighter, Accurate for
  every other game.
- **Fast**: turns of 512 cycles (128 for Marvel Super Heroes vs. Street Fighter, which hangs at boot with longer
  turns). Only checked for the four games above.
- **Accurate (64)**: turns of 64 cycles.
- **Exact (lockstep)**: Kronos's original 32-cycle lockstep, the slowest.

The pause menu shows the timing in use. Games whose computer opponents depend on timing (Marvel Super Heroes vs.
Street Fighter) make different choices under each setting; that is expected.

On the Controls page (Y in the game list): who is player 1, either the GamePad and the first controller together
(the second controller is player 2), or the GamePad alone (the first controller is player 2). Saved for all games.

The splash is the Wii U Menu's loading picture; `splash=1` in `settings.txt` adds the app's own (3 seconds, A
skips it, with the version and commit).

## Controls

| Saturn | Wii U |
|---|---|
| D-pad | D-pad or left stick |
| A B C | Y B A |
| X Y Z | L X R |
| L / R | ZL / ZR |
| Start | + |

The same on the GamePad, Pro Controller and Classic Controller. In the game list: Up/Down choose, Left/Right a
page, A play, X settings for this game, Y controls, HOME quit.

In a game:

| Action | Buttons |
|---|---|
| Pause menu (resume, save/load state, state slot, record scene, reset, back to the game list, quit) | HOME |
| Save / load state slot 1 | hold − and press L / R |
| Start / stop recording a scene (a red mark shows while recording) | hold − and press ZL |
| Quit to the Wii U Menu | hold − and + for a second |

HOME opens the app's pause menu, not the Wii U HOME menu. "Back to the game list" restarts the app (Kronos starts
one game per launch), which takes a few seconds.

## Building for Wii U

See [BUILDING-WiiU.md](wiiu/BUILDING-WiiU.md).

## Credits

- **Kronos** — FCare and the Kronos contributors.
- **Yabause and uoYabause**, which Kronos is built on, and their authors (`yabause/AUTHORS`).
- **libretro** — the libretro API and libretro-common, which the core is built around.
- **Musashi** — Karl Stenerud's 68000 core, used for the Saturn's sound CPU.
- **nullDC for the Wii / Wii U** — the PowerPC instruction emitters the SH-2 recompiler uses.
- **libchdr**, with FLAC, zlib and the LZMA SDK — CHD disc images.
- **CafeGLSL** — Exzap's GLSL compiler for the Wii U, based on Mesa; compiles the renderer's shaders (the app ships
  them compiled).
- **wut** (Wii U toolchain & library) — the devkitPro / wut team.
- **Aroma** and the Wii U homebrew community.
- **Wii U port & optimizations** — perfcrash26, with Claude Opus 5.5 (see below).

Licences and notices for all of these: [THIRD-PARTY-NOTICES-WiiU.md](wiiu/THIRD-PARTY-NOTICES-WiiU.md); the same
texts are inside the app (`THIRD-PARTY-NOTICES.txt`, `COPYING.txt`). Kronos and this port are under the GNU General
Public License, version 2 or later (`yabause/COPYING`). This is an independent build, not supported by the Kronos
team: see the disclaimer in [README.md](README.md).

## AI / Claude Disclosure

This Wii U port — the SH-2 recompiler, the CPU scheduling, the GX2 renderer, the threading and multi-core layout,
the big-endian fixes, the AX audio, the player app, and the build and test tooling — was developed by perfcrash26
working with **Claude Opus 5.5 (Anthropic's AI coding assistant, via Claude Code)**. Claude wrote and edited the
code, ran the build-and-test cycles, and analyzed the profiling data; every change was directed and reviewed, and
tested in an emulator and on real hardware (see [known issues](wiiu/KNOWN-ISSUES-WiiU.md) for what is not yet tested
on a console). The Kronos emulator is the work of its developers (see Credits).
