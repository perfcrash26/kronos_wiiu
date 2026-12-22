/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U player; see yabause/COPYING) */
/* Kronos Wii U player internals shared by player.c (core glue, game loop) and player_menu.c (launcher, pause menu,
 * settings). Not a public interface. */
#ifndef PLAYER_INT_H
#define PLAYER_INT_H
#include <stddef.h>
#include <stdint.h>
#include "log_wiiu.h"
#include "pads_wiiu.h"

#define HOME_DIR "fs:/vol/external01/wiiu/kronos"
#define HOME_DIR_SHOWN "sd:/wiiu/kronos"
#define PLAYER_VERSION "Kronos player"
#ifndef PLAYER_RELEASE
#define PLAYER_RELEASE "Exp1 diag"	/* the release name the launcher shows (Makefile: Exp1, or Exp1 diag) */
#endif
#ifndef PLAYER_BUILD
#define PLAYER_BUILD "dev"
#endif
#ifndef PLAYER_COMMIT
#define PLAYER_COMMIT "unknown"	/* the short git hash of the build (+"-dirty"), from build-player.sh */
#endif
#define MAX_GAMES 300

/* WHBProcIsRunning (serves ProcUI); once it says no, the system is closing the app and the picture is frozen */
int player_running(void);

/* ---- game list (player.c) ---- */
extern char games[MAX_GAMES][300];	/* full paths */
extern char names[MAX_GAMES][128];	/* file names without the extension, sorted */
extern int n_games;
void games_scan(void);
int bios_find(char *name, size_t n);	/* 1 and the file name if a BIOS the core accepts is in system/ */

/* ---- settings (player_menu.c) ----
 * settings.txt (all games): padmap=shared|separate (pads_padmap, pads_wiiu.h), splash=1 (the app's own
 * splash at start; default 0: only the Wii U Menu loading picture).
 * gamecfg/<game>.txt: cart=auto|none|1M_ram|4M_ram, timing=auto|fast|accurate|exact. */
extern char cfg_cart[16];	/* auto (by product number, cart_db.c), none, 1M_ram or 4M_ram */
/* Timing (how finely the two SH-2s take turns, krprobe.h kr_sched): auto = fast for the games in the core's per-game
 * table (krblk.c kr_games: NiGHTS, Contra, Sonic R, MSHvSF), accurate for all others */
enum { TIMING_AUTO, TIMING_FAST, TIMING_ACCURATE, TIMING_EXACT, TIMING_N };
extern int cfg_timing;
extern int cfg_splash;	/* settings.txt splash= (default 0) */
extern const char *const timing_vals[TIMING_N];	/* auto fast accurate exact (the settings file's words) */
extern const char *const timing_labels[TIMING_N];
const char *player_timing_now(void);	/* player.c: the running game's timing, for the pause menu */
const char *cart_db_lookup(const char *product, const char **name);	/* cart_db.c: none / 1M_ram / 4M_ram */
void settings_load_global(void);
void settings_load_game(int g);

/* ---- save states for the loaded game, slots 1-4 (player.c) ---- */
int state_save_slot(int slot);
int state_load_slot(int slot);
int state_slot_used(int slot);
void player_reset_game(void);

/* ---- scene recording (player.c): a state plus the pads' input log, replayed by kronos_bench (replay=) ---- */
int scene_rec_start(void);		/* saves scenes/<game>_<n>.state, logs from the next frame; 0: failed */
int scene_rec_stop(const char *why);	/* writes <game>_<n>.inp and .txt; 0: not recording or the write failed */
int scene_recording(void);
const char *scene_name(void);		/* <game>_<n> of the current or last recording */
unsigned scene_frames(void);		/* frames logged so far */

/* ---- the screen (player.c): the menus' picture goes to the GX2 renderer's thread (gxr_ui_show) ---- */
void player_ui_backdrop(int on);	/* 1: the game's last picture behind the pause menu (read back now), 0: none */

/* ---- input: ../common/pads_wiiu.h; here the menus' view of it (player_menu.c) ---- */
uint32_t input_ui(void);		/* input_read, then the UI_B_* buttons held */

/* ---- menus (player_menu.c) ---- */
int menu_launcher(const char *autostart, const char *message);	/* games[] index to play, -1: quit */
enum { MENU_RESUME, MENU_TO_LIST, MENU_QUIT };
int menu_ingame(const char *title);
/* the canvas shown stays up until A or B is pressed (held buttons count once released), ms milliseconds pass
 * (ms <= 0: no limit) or the system closes the app: the splash (splash.c) and a failed start (load_screen.c) */
void menu_hold(int ms);
#endif
