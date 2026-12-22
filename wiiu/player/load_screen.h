/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Kronos player: the loading screen (load_screen.c), from the game list to the game's first picture. The game's name
 * with its file name under it, and the stage the start is in; when the game cannot start, the reason and
 * "A: back to the game list". player.c calls the stages and reports a failure; the wait is player_menu.c's menu_hold.
 * The disc check is here too: what the player can tell about a game file before the core gets it.
 * Drawing and the check are plain C (tested on x86: wiiu/tests/player). */
#ifndef LOAD_SCREEN_H
#define LOAD_SCREEN_H
#include <stddef.h>

/* the stages, in order: the disc header and retro_load_game; the first frame's YabauseInit (the BIOS, the disc
 * drive); the first frame done, until the game's picture replaces the screen */
enum { LOAD_READING, LOAD_STARTING, LOAD_FIRST_FRAME, LOAD_STAGES };
/* why a game did not start; only what the player can detect */
enum {
	LOAD_OK,
	LOAD_NO_BIOS,	/* retro_load_game failed and no BIOS the core accepts is in system/ (bios_find) */
	LOAD_NO_DISC,	/* the game's file does not open */
	LOAD_NO_TRACK,	/* a track file the .cue names is not found (where the core looks: as written, then next to
			   the .cue) */
	LOAD_CORE,	/* retro_load_game failed with a BIOS in place */
	LOAD_WHY_N
};

/* LOAD_OK, LOAD_NO_DISC or LOAD_NO_TRACK (the track's file name in missing) */
int load_disc_check(const char *path, char *missing, size_t n);
/* the game being started: its name and its path (the file name is shown) */
void load_screen_game(const char *name, const char *path);
/* the canvas only (not shown); detail: the file the failure is about, or NULL */
void load_screen_draw(int stage);
void load_screen_draw_failed(int why, const char *detail);
/* drawn and shown */
void load_screen_stage(int stage);
/* drawn, shown and held until A (hold_ms <= 0) or for hold_ms */
void load_screen_failed(int why, const char *detail, int hold_ms);
#endif
