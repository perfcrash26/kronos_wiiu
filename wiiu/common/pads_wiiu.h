/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* Controllers of the Wii U frontends and the two Saturn pads, see pads_wiiu.c */
#ifndef PADS_WIIU_H
#define PADS_WIIU_H
#include <stddef.h>
#include <stdint.h>
extern int pads_padmap;		/* 0: GamePad and controller 1 are player 1; 1: GamePad alone is player 1 */
/* controller buttons by their Wii U names, the same bits for the GamePad, Pro and Classic Controllers */
enum {
	PB_A = 1 << 0, PB_B = 1 << 1, PB_X = 1 << 2, PB_Y = 1 << 3,
	PB_UP = 1 << 4, PB_DOWN = 1 << 5, PB_LEFT = 1 << 6, PB_RIGHT = 1 << 7,
	PB_L = 1 << 8, PB_R = 1 << 9, PB_ZL = 1 << 10, PB_ZR = 1 << 11,
	PB_PLUS = 1 << 12, PB_MINUS = 1 << 13, PB_HOME = 1 << 14,
};
/* Saturn pad buttons */
enum {
	SAT_UP = 1 << 0, SAT_DOWN = 1 << 1, SAT_LEFT = 1 << 2, SAT_RIGHT = 1 << 3,
	SAT_A = 1 << 4, SAT_B = 1 << 5, SAT_C = 1 << 6, SAT_X = 1 << 7, SAT_Y = 1 << 8, SAT_Z = 1 << 9,
	SAT_L = 1 << 10, SAT_R = 1 << 11, SAT_START = 1 << 12,
};
#define SAT_PORTS 2
#define PAD_DEVS 5	/* 0: the GamePad, 1-4: Wii Remote channels 1-4 */
enum { PAD_NONE, PAD_GAMEPAD, PAD_PRO, PAD_CLASSIC, PAD_OTHER };	/* PAD_OTHER: a Remote without a usable extension */
typedef struct {
	int type;	/* PAD_* */
	int player;	/* 0 or 1, -1: not in the game (menus only) */
	int ext;	/* Wii Remote channels: KPAD's extension type as read (WPAD_EXT_*), for the log */
	uint32_t pb;	/* PB_* held, directions from the D-pad or the left stick */
	uint32_t stick;	/* the PB_ directions that come from the left stick alone (for the log) */
} pad_dev;
extern pad_dev pad_devs[PAD_DEVS];
extern uint32_t input_all;		/* PB_* held on any controller (menus, shortcuts) */
extern uint32_t input_saturn[SAT_PORTS];	/* SAT_* for Saturn ports 1 and 2 */
extern int input_quit_hold;		/* ticks - and + have been held together */
extern int input_log;			/* padlog=1: a PAD line whenever the state changes */
extern unsigned input_shots;		/* script "shot" points passed (each holds the app still for 2.5 s) */
extern uint32_t input_tick;
void input_init(void);
void input_load_script(const char *path);
void input_read(void);			/* one tick: every controller (and the test script) */
void input_swallow_held(void);		/* buttons held now reach the game only after they were released */
const char *pad_type_name(int type);
void sat_names(uint32_t sat, char *out, size_t n);	/* "UP A START" */
/* the default mapping, for the Controls page and the log: Saturn button name and the controller button on it */
typedef struct { const char *saturn, *wiiu; uint32_t pb, sat; } pad_mapping;
extern const pad_mapping pad_map[];
extern const int pad_map_n;
#endif
