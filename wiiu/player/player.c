/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U player; see yabause/COPYING) */
/*
 * Kronos Wii U player: a libretro frontend a person can use (pick a game, play, pause, save states, quit), ported
 * from the Yabause Wii U player to the Kronos core with the GX2 renderer.
 * Usage, files and controls: README.md next to this file.
 *
 *   - picture: the GX2 renderer (wiiu/video, gxr.h) composes and presents the game on its own thread (core 0).
 *     The menus are drawn on the CPU (ui/ui.c) and handed to that thread (gxr_ui_show), which shows them instead
 *     of the game picture; the pause menu is drawn over the game's last picture, read back (gxr_ui_snapshot).
 *     The render thread is started before the first game, so the launcher has a screen.
 *   - screens of our own (ui/ui.c): the splash at start (splash.c; off: settings.txt splash=1 shows it), the launcher and
 *     pause menu (player_menu.c), the loading screen from the list to the game's first picture (load_screen.c).
 *   - sound: AX; the emulation is paced by the audio clock (audio_ax.c), without AX by a timer.
 *   - emulation and generated code (the SH-2 recompiler, kronos_sh2core=12) on the main thread, core 1.
 *   - one game per launch: Kronos does not start a second game in one process the way it starts the first
 *     (some BIOS work RAM differs), so "Back to the game list" restarts the app (SYSRelaunchTitle) with a note
 *     (relaunch.txt) that makes it skip the autostart.
 *   - states (kronos_bench's way): loaded only after the first retro_run (the core runs YabauseInit in its first
 *     frame and would wipe an earlier state); an extended RAM cartridge's memory is not in core states and is
 *     written beside the state (<state>.cart) and read back after it.
 *
 * Two builds (wiiu/player/Makefile): the release (KR_RELEASE=1, "Exp1") logs nothing and has no measurement; the
 * diag build ("Exp1 diag", the default) logs to the Cafe log (and over UDP with netwait), for tests.
 *
 * config.txt (sd:/wiiu/kronos/config.txt, key=value), for development and tests:
 *   autostart=<n or text>   start the n-th game of the list (1-based) or the first whose name contains the text
 *   exit_frames=<n>         quit to the Wii U Menu after n game frames (counted over the whole launch)
 *   test_input=<file>       scripted controllers and screenshot points (../common/pads_wiiu.c); a name without a
 *                           path is looked up in sd:/wiiu/kronos
 *   hashevery=<n>           a MEM line (work RAM, sound RAM, VDP1/VDP2 RAM, colour RAM hashes) every n frames
 *                           (diag builds)
 *   test_loadstate=<name>   load states/<name> right after the game's first frame
 *   fixedtime=1             the Saturn clock starts at a fixed time (repeatable runs)
 *   netwait=<ms>            log over UDP as well, waiting up to this long for the network at start (default 0);
 *                           diag builds
 *   fsraw=0|1               disc reads below Aroma's FS hooks (default 1, fsraw_wiiu.c)
 *   audio=0                 no AX (timer pacing)
 *   gx_bmpls=0              renderer: a bitmap with line scroll wraps inside its rows (the old path; default 1 reads
 *                           on into the next row as Kronos-GL: NiGHTS intro movie, wiiu/tests/gxr)
 *   timing=fast|accurate|exact   the Timing setting for every game (over gamecfg's), for tests
 *   kronos_<option>=<v>     a core option (yabause/src/libretro/libretro_core_options.h)
 *   scene_shotevery=<n>     while a scene records: the composed picture after every n-th recorded frame to
 *                           scenes/<scene>_f<NNNNN>.ppm (kronos_bench's shot names count the same frames)
 * Scene recording (benchmark scenes, see "scene recording" below): the pause menu's Record scene / Stop recording,
 * or hold - and press ZL. Files in sd:/wiiu/kronos/scenes.
 * Diag builds: after a save or load, STATEHASH lines give the memory hashes of the next 8 frames (a load of a state
 * is good when its lines equal the ones after the save, with no input and fixedtime=1).
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>

#include "libretro.h"
#include "gxr.h"
#include "krfast.h"	/* the fast paths' switches: kr_scu_idle, kr_scsp_sync */
#include "krsched.h"	/* the SH-2 scheduler (Timing): kr_sched, kr_sched_game */

#include <coreinit/systeminfo.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <proc_ui/procui.h>
#include <sysapp/launch.h>
#include <whb/proc.h>
#include "audio_ax.h"
#include "fsraw_wiiu.h"
#include "codegen_wiiu.h"
#include "player_int.h"
#include "state_ext.h"	/* <state>.ext: what states leave out (scenes) */
extern uint32_t YabauseGetFrameCount(void);
#include "ui/ui.h"
#include "splash.h"
#include "load_screen.h"

/* the GX2 renderer (wiiu/video): leaving (gxr_replay.c) */
extern void gxr_freeze(void);

static void core_log(enum retro_log_level level, const char *fmt, ...)
{
#if KR_RELEASE
	(void)level;	/* the release build logs nothing */
	(void)fmt;
#else
	char buf[800];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	blog("core%d: %s", (int)level, buf);
#endif
}

/* ---- config ---- */
#define MAX_OPTS 32
static char opt_key[MAX_OPTS][48], opt_val[MAX_OPTS][48];
static int n_opts;
static char cfg_autostart[100];
static int cfg_hash_every, cfg_fixedtime, cfg_audio = 1;
static int cfg_bmp_ls = 1;	/* config.txt gx_bmpls=0: bitmap line scroll wraps in the row (the old renderer path, gxr.h) */
static int cfg_timing_force = -1;	/* timing=: every game's Timing (tests) */
#if !KR_RELEASE	/* diag builds: the test keys */
static char cfg_test_input[300], cfg_loadstate[100];
static int cfg_exit_frames, cfg_netwait;
static int cfg_scene_shots;	/* scene_shotevery=<n>: test, the composed picture every n recorded frames as a PPM */
#endif
static char cfg_note[8][120];	/* config lines that could not be used: logged once the log is up */
static int n_cfg_note;

static void set_opt(const char *k, const char *v)
{
	int i;
	for (i = 0; i < n_opts; i++)
		if (!strcmp(opt_key[i], k))
			break;
	if (i == n_opts) {
		if (n_opts == MAX_OPTS)
			return;
		n_opts++;
	}
	snprintf(opt_key[i], sizeof(opt_key[i]), "%s", k);
	snprintf(opt_val[i], sizeof(opt_val[i]), "%s", v);
}

static const char *get_opt(const char *k)
{
	int i;
	for (i = 0; i < n_opts; i++)
		if (!strcmp(opt_key[i], k))
			return opt_val[i];
	return NULL;
}

static void read_config(void)
{
	char line[300];
	FILE *f = fopen(HOME_DIR "/config.txt", "r");
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		char *k = line, *v, *e;
		while (*k == ' ' || *k == '\t')
			k++;
		e = k + strlen(k);
		while (e > k && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '))
			*--e = 0;
		if (!*k || *k == '#' || !(v = strchr(k, '=')))
			continue;
		*v++ = 0;
		if (!strcmp(k, "fsraw")) wiiu_fsraw_on = atoi(v);
		else if (!strcmp(k, "audio")) cfg_audio = atoi(v);
		else if (!strcmp(k, "gx_bmpls")) cfg_bmp_ls = atoi(v);
		else if (!strncmp(k, "kronos_", 7)) set_opt(k, v);
#if !KR_RELEASE	/* diag builds: the test keys */
		else if (!strcmp(k, "autostart")) snprintf(cfg_autostart, sizeof(cfg_autostart), "%s", v);
		else if (!strcmp(k, "exit_frames")) cfg_exit_frames = atoi(v);
		else if (!strcmp(k, "test_input")) {
			if (strchr(v, '/'))
				snprintf(cfg_test_input, sizeof(cfg_test_input), "%s", v);
			else
				snprintf(cfg_test_input, sizeof(cfg_test_input), HOME_DIR "/%s", v);
		}
		else if (!strcmp(k, "hashevery")) cfg_hash_every = atoi(v);
		else if (!strcmp(k, "netwait")) cfg_netwait = atoi(v);
		else if (!strcmp(k, "test_loadstate")) snprintf(cfg_loadstate, sizeof(cfg_loadstate), "%s", v);
		else if (!strcmp(k, "padlog")) input_log = atoi(v);
		else if (!strcmp(k, "fixedtime")) cfg_fixedtime = atoi(v);
		else if (!strcmp(k, "scene_shotevery")) cfg_scene_shots = atoi(v);
		else if (!strcmp(k, "timing")) {
			int t;
			for (t = TIMING_FAST; t < TIMING_N; t++)
				if (!strcmp(v, timing_vals[t]))
					cfg_timing_force = t;
		}
#endif
		else if (n_cfg_note < 8)
			snprintf(cfg_note[n_cfg_note++], sizeof(cfg_note[0]), "config: unknown key %s", k);
	}
	fclose(f);
}

/* the Saturn's clock: real time, or a fixed start for repeatable test runs */
time_t time(time_t *t)
{
	time_t v = cfg_fixedtime ? (time_t)1527811200 :
		   (time_t)(OSTicksToSeconds(OSGetTime()) + 946684800ll);	/* OSGetTime counts from 2000-01-01 */
	if (t)
		*t = v;
	return v;
}

/* the same rand() on every host, so runs repeat */
static uint32_t rand_state = 1;
void srand(unsigned seed) { rand_state = seed; }
int rand(void)
{
	rand_state = rand_state * 1103515245u + 12345u;
	return (int)((rand_state >> 1) & 0x7fffffff);
}

/* ---- libretro callbacks ---- */
static char sys_dir[300] = HOME_DIR "/system", save_dir[300] = HOME_DIR "/saves";
static int frame_no, audio_ok, render_ok;
static unsigned dupes, pictures;
static uint32_t ahash;
static uint64_t audio_frames;

static bool environment(unsigned cmd, void *data)
{
	switch (cmd & 0xffff) {
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		*(const char **)data = sys_dir;
		return true;
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char **)data = save_dir;
		return true;
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		return true;
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback *)data)->log = core_log;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable *v = data;
		v->value = get_opt(v->key);
		return v->value != NULL;
	}
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
		*(bool *)data = false;
		return true;
	case RETRO_ENVIRONMENT_GET_CAN_DUPE:
		*(bool *)data = true;
		return true;
	default:
		return false;
	}
}

/* the GX2 renderer presents by itself: the core hands over repeats (NULL) only */
static void video_refresh(const void *data, unsigned w, unsigned h, size_t pitch)
{
	(void)w;
	(void)h;
	(void)pitch;
	if (data)
		pictures++;
	else
		dupes++;
}

static inline uint32_t fnv16(uint32_t h, uint16_t v)
{
	h = (h ^ (v & 0xff)) * 0x01000193u;
	return (h ^ (v >> 8)) * 0x01000193u;
}

static size_t audio_batch(const int16_t *d, size_t n)
{
	size_t i;
	if (cfg_hash_every)
		for (i = 0; i < n * 2; i++)
			ahash = fnv16(ahash, (uint16_t)d[i]);
	audio_frames += n;
	if (audio_ok)
		audio_ax_push(d, n);
	return n;
}

static void audio_sample(int16_t l, int16_t r)
{
	int16_t s[2] = { l, r };
	audio_batch(s, 1);
}

static void input_poll(void) {}

/* the core's pad: libretro B/A/R are Saturn A/B/C, Y/X/L are X/Y/Z, L2/R2 are L/R (libretro.c) */
static const struct { unsigned id; uint32_t sat; } retro_sat[] = {
	{ RETRO_DEVICE_ID_JOYPAD_UP, SAT_UP }, { RETRO_DEVICE_ID_JOYPAD_DOWN, SAT_DOWN },
	{ RETRO_DEVICE_ID_JOYPAD_LEFT, SAT_LEFT }, { RETRO_DEVICE_ID_JOYPAD_RIGHT, SAT_RIGHT },
	{ RETRO_DEVICE_ID_JOYPAD_B, SAT_A }, { RETRO_DEVICE_ID_JOYPAD_A, SAT_B }, { RETRO_DEVICE_ID_JOYPAD_R, SAT_C },
	{ RETRO_DEVICE_ID_JOYPAD_Y, SAT_X }, { RETRO_DEVICE_ID_JOYPAD_X, SAT_Y }, { RETRO_DEVICE_ID_JOYPAD_L, SAT_Z },
	{ RETRO_DEVICE_ID_JOYPAD_L2, SAT_L }, { RETRO_DEVICE_ID_JOYPAD_R2, SAT_R },
	{ RETRO_DEVICE_ID_JOYPAD_START, SAT_START },
};
#define N_RETRO_SAT (sizeof(retro_sat) / sizeof(retro_sat[0]))

static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
	unsigned i;
	(void)index;
	if (port >= SAT_PORTS || (device & RETRO_DEVICE_MASK) != RETRO_DEVICE_JOYPAD)
		return 0;
	for (i = 0; i < N_RETRO_SAT; i++)
		if (retro_sat[i].id == id)
			return (input_saturn[port] & retro_sat[i].sat) != 0;
	return 0;
}

#if !KR_RELEASE
/* SAT_* as the libretro joypad bits the core reads (the scene input log's masks) */
static unsigned sat_to_retro(uint32_t sat)
{
	unsigned i, m = 0;
	for (i = 0; i < N_RETRO_SAT; i++)
		if (sat & retro_sat[i].sat)
			m |= 1u << retro_sat[i].id;
	return m;
}
#endif

/* ---- the screen: the menus' canvas goes to the renderer's thread ---- */
static void gxr_line(const char *l) { blog("%s", l); }

void ui_present(const uint32_t *rgba)
{
	if (render_ok)
		gxr_ui_show(rgba);
}

void player_ui_backdrop(int on)
{
	const uint8_t *p = NULL;
	unsigned w = 0, h = 0, sw = 0, sh = 0;
	if (on && render_ok) {
		gxr_drain();	/* the frames run so far are composed */
		p = gxr_ui_snapshot(&w, &h);
		blog("menu: backdrop %ux%u%s", w, h, p ? "" : " (none)");
		gxr_display_size(w, h, &sw, &sh);	/* the shape the game picture has on screen */
	}
	ui_set_backdrop(p, w, h, sw, sh);
}

/* ---- memory hashes (as kronos_bench's MEM lines): work RAM and sound RAM are host-order 16-bit words, VDP1/VDP2
 * RAM bytes in Saturn order, colour RAM words; read from the arrays, not over the bus ---- */
extern uint8_t *HighWram, *LowWram, *SoundRam, *Vdp1Ram, *Vdp2Ram, *Vdp2ColorRam;

static uint32_t hash_bytes(const uint8_t *p, size_t n)
{
	uint32_t h = 0x811c9dc5u;
	size_t i;
	if (!p)
		return 0;
	for (i = 0; i < n; i++)
		h = (h ^ p[i]) * 0x01000193u;
	return h;
}

static uint32_t hash_words(const uint8_t *p, size_t n)
{
	const uint16_t *w = (const uint16_t *)p;
	uint32_t h = 0x811c9dc5u;
	size_t i;
	if (!p)
		return 0;
	for (i = 0; i < n / 2; i++)
		h = fnv16(h, w[i]);
	return h;
}

/* kronos_bench's MEM hashes: high and low work RAM, sound RAM, VDP1 RAM, VDP2 RAM, colour RAM */
static void mem_hashes(uint32_t *h)
{
	h[0] = hash_words(HighWram, 0x100000);
	h[1] = hash_words(LowWram, 0x100000);
	h[2] = hash_words(SoundRam, 0x80000);
	h[3] = hash_bytes(Vdp1Ram, 0x80000);
	h[4] = hash_bytes(Vdp2Ram, 0x80000);
	h[5] = hash_words(Vdp2ColorRam, 0x1000);
}

static void mem_hash_line(const char *tag, const char *what)
{
	uint32_t h[6], all = 0x811c9dc5u;
	int i;
	mem_hashes(h);
	for (i = 0; i < 6; i++)
		all = (all ^ h[i]) * 0x01000193u;
	blog("%s %s f=%d all=%08x hwram=%08x lwram=%08x sndram=%08x vdp1ram=%08x vdp2ram=%08x cram=%08x", tag, what,
	     frame_no, all, h[0], h[1], h[2], h[3], h[4], h[5]);
}

/* ---- game list ---- */
char games[MAX_GAMES][300], names[MAX_GAMES][128];
int n_games;

static int has_ext(const char *n, const char *ext)
{
	const char *e = strrchr(n, '.');
	return e && !strcasecmp(e, ext);
}

static int is_game(const char *n)
{
	return has_ext(n, ".cue") || has_ext(n, ".chd") || has_ext(n, ".iso");
}

/* games in <dir> and one level of subfolders. A .iso next to a .cue of the same name is that .cue's data track
 * and is not listed by itself. */
static void scan(const char *dir, int depth)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	if (!d)
		return;
	while ((e = readdir(d))) {
		char p[300], *dot;
		struct stat st;
		if (e->d_name[0] == '.')
			continue;
		if (snprintf(p, sizeof(p), "%s/%s", dir, e->d_name) >= (int)sizeof(p))
			continue;
		if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
			if (depth == 0)
				scan(p, 1);
			continue;
		}
		if (!is_game(e->d_name) || n_games >= MAX_GAMES || strlen(e->d_name) >= sizeof(names[0]))
			continue;
		if (!has_ext(e->d_name, ".cue")) {
			char cue[304];
			snprintf(cue, sizeof(cue), "%s", p);
			strcpy(strrchr(cue, '.'), ".cue");
			if (stat(cue, &st) == 0)
				continue;
		}
		snprintf(games[n_games], sizeof(games[0]), "%s", p);
		snprintf(names[n_games], sizeof(names[0]), "%s", e->d_name);
		if ((dot = strrchr(names[n_games], '.')))
			*dot = 0;
		n_games++;
	}
	closedir(d);
}

void games_scan(void)
{
	int i, j;
	n_games = 0;
	scan(HOME_DIR "/games", 0);
	for (i = 1; i < n_games; i++)	/* by name */
		for (j = i; j > 0 && strcasecmp(names[j - 1], names[j]) > 0; j--) {
			char t[300];
			memcpy(t, games[j], sizeof(games[0]));
			memcpy(games[j], games[j - 1], sizeof(games[0]));
			memcpy(games[j - 1], t, sizeof(games[0]));
			memcpy(t, names[j], sizeof(names[0]));
			memcpy(names[j], names[j - 1], sizeof(names[0]));
			memcpy(names[j - 1], t, sizeof(names[0]));
		}
	blog("games: %d found in " HOME_DIR_SHOWN "/games", n_games);
	for (i = 0; i < n_games; i++)
		blog("games: %d %s", i + 1, games[i]);
}

/* the names the core looks for in the system directory (libretro.c retro_load_game) */
int bios_find(char *name, size_t n)
{
	static const char *const bios[] = { "kronos/saturn_bios.bin", "saturn_bios.bin", "sega_101.bin", "mpr-17933.bin" };
	unsigned i;
	for (i = 0; i < sizeof(bios) / sizeof(bios[0]); i++) {
		char p[400];
		struct stat st;
		snprintf(p, sizeof(p), "%s/%s", sys_dir, bios[i]);
		if (stat(p, &st) == 0 && st.st_size > 0) {
			if (name)
				snprintf(name, n, "%s", bios[i]);
			return 1;
		}
	}
	return 0;
}

/* ---- backup RAM (the Saturn's internal save memory; Kronos: BupRam, 32 KB, sys/memory/src/memory.c). The core
 * writes saves/kronos/saturn/<game>.ram only when the game closes, so a power-off would lose the save: the player
 * also writes it while the game runs, at a frame boundary on the main thread: 2 seconds after the game wrote to it
 * (BupRamWritten), at most every 10 seconds, and at once when the pause menu opens. The file is the memory byte for
 * byte (T123Save type 1). Written to <file>.new with fsync, then renamed; a .new left alone by a power-off between
 * the remove and the rename is taken back at the next start of the game. ---- */
extern uint8_t *BupRam;
extern uint8_t BupRamWritten;
extern uint32_t backup_file_size;
#define BUP_EVERY_S 10
#define BUP_SETTLE_S 2
static OSTime bup_last, bup_dirty_since;
static char game_name[128];

static void bup_path(char *out, size_t n)
{
	snprintf(out, n, "%s/kronos/saturn/%s.ram", save_dir, game_name);
}

/* a backup RAM image starts with the Saturn's format mark */
static int bup_valid(const uint8_t *d, long size)
{
	return size >= 16 && !memcmp(d, "BackUpRam Format", 16);
}

static void bup_recover(void)
{
	char p[500], tmp[510];
	struct stat st;
	bup_path(p, sizeof(p));
	snprintf(tmp, sizeof(tmp), "%s.new", p);
	if (!stat(tmp, &st)) {
		if (stat(p, &st) != 0 && !rename(tmp, p))
			blog("SAVE recovered %s from an interrupted write", p);
		else
			remove(tmp);
	}
	blog("SAVE backup RAM file %s: %s", p, stat(p, &st) ? "none yet (the core formats the memory)" : "found");
}

static int bup_write(const uint8_t *data, uint32_t size)
{
	char p[500], tmp[510];
	FILE *f;
	int ok;
	bup_path(p, sizeof(p));
	snprintf(tmp, sizeof(tmp), "%s.new", p);
	f = fopen(tmp, "wb");
	ok = f && fwrite(data, 1, size, f) == size && !fflush(f) && !fsync(fileno(f));
	if (f && fclose(f))
		ok = 0;
	if (ok) {
		remove(p);	/* rename doesn't replace a file on FAT */
		ok = !rename(tmp, p);
	} else if (f)
		remove(tmp);
	return ok;
}

/* force: write if the game wrote to the memory at all since the last write (pause menu); otherwise only when the
 * last write is BUP_EVERY_S old */
static void bup_flush(int force, const char *why)
{
	char p[500];
	int ok;
	OSTime t0 = OSGetSystemTime();
	if (!BupRam || !BupRamWritten)
		return;
	if (!force && bup_last && t0 - bup_last < (OSTime)OSSecondsToTicks(BUP_EVERY_S))
		return;
	bup_last = t0;
	bup_dirty_since = 0;
	BupRamWritten = 0;	/* a write by the game from here on asks for the next file */
	bup_path(p, sizeof(p));
	ok = bup_valid(BupRam, backup_file_size) && bup_write(BupRam, backup_file_size);	/* never a memory that lost its mark */
	if (!ok)
		BupRamWritten = 1;	/* try again later */
	blog("SAVE %s %s (%u bytes) at frame %d (%s, %u ms)", ok ? "written" : "write FAILED", p, (unsigned)backup_file_size,
	     frame_no, why, (unsigned)OSTicksToMilliseconds(OSGetSystemTime() - t0));
}

/* ---- the cartridge: the extended RAM cartridge's memory is not in the core's states ---- */
typedef struct { int carttype; } cart_head;	/* sys/memory/include/cs0.h cartridge_struct starts so */
extern cart_head *CartridgeArea;
extern uint8_t DMAMappedMemoryReadByte(uint32_t addr);	/* the bus as the DMA sees it (memory.c) */
extern void DMAMappedMemoryWriteByte(uint32_t addr, uint8_t val);

static int cart_areas(uint32_t *start, uint32_t *len)
{
	int t = CartridgeArea ? CartridgeArea->carttype : 0;
	if (t == 7) {	/* CART_DRAM32MBIT */
		start[0] = 0x02400000; len[0] = 0x400000;
		return 1;
	}
	if (t == 6) {	/* CART_DRAM8MBIT */
		start[0] = 0x02400000; len[0] = 0x80000;
		start[1] = 0x02600000; len[1] = 0x80000;
		return 2;
	}
	return 0;
}

static const char *cart_name(void)
{
	int t = CartridgeArea ? CartridgeArea->carttype : -1;
	return t == 0 ? "none" : t == 6 ? "1 MB RAM" : t == 7 ? "4 MB RAM" : t == 12 ? "16 MB RAM" : t >= 2 && t <= 5 ? "backup RAM" : "?";
}

/* <state>.cart: bytes as the bus reads them (kronos_bench's format, one file serves both hosts). save: written to
 * .new and renamed; load: a missing file leaves the cartridge as it is */
static int cart_state(const char *state, int save)
{
	char p[520], tmp[530];
	uint32_t start[2], len[2], k, total = 0;
	int i, n = cart_areas(start, len), ok = 1;
	uint8_t *buf;
	FILE *f;
	snprintf(p, sizeof(p), "%s.cart", state);
	if (!n) {
		if (save)
			remove(p);
		return 1;
	}
	for (i = 0; i < n; i++)
		total += len[i];
	if (!(buf = malloc(total)))
		return 0;
	if (save) {
		uint8_t *q = buf;
		for (i = 0; i < n; i++)
			for (k = 0; k < len[i]; k++)
				*q++ = DMAMappedMemoryReadByte(start[i] + k);
		snprintf(tmp, sizeof(tmp), "%s.new", p);
		f = fopen(tmp, "wb");
		ok = f && fwrite(buf, 1, total, f) == total;
		if (f && fclose(f))
			ok = 0;
		if (ok) {
			remove(p);
			ok = !rename(tmp, p);
		} else if (f)
			remove(tmp);
	} else if ((f = fopen(p, "rb"))) {
		const uint8_t *q = buf;
		ok = fread(buf, 1, total, f) == total;
		fclose(f);
		if (ok)
			for (i = 0; i < n; i++)
				for (k = 0; k < len[i]; k++)
					DMAMappedMemoryWriteByte(start[i] + k, *q++);
	} else
		total = 0;
	free(buf);
	blog("STATE %s %s: %u bytes of cartridge RAM%s", save ? "save" : "load", p, (unsigned)total, ok ? "" : " FAILED");
	return ok;
}

/* ---- save states: states/<game>.state1 .. .state4 ---- */
static int state_watch;	/* frames left for which the memory hashes are logged after a save or load */
static char state_watch_what[24];

static void state_path(int slot, char *out, size_t n)
{
	snprintf(out, n, HOME_DIR "/states/%s.state%d", game_name, slot);
}

int state_slot_used(int slot)
{
	char p[500];
	struct stat st;
	state_path(slot, p, sizeof(p));
	return stat(p, &st) == 0 && st.st_size > 0;
}

static uint32_t buf_hash(const uint8_t *p, size_t n)
{
	return hash_bytes(p, n);
}

/* written to <state>.new, then renamed over the old state, so a failed write keeps the old one */
static int state_save_file(const char *p, const char *what)
{
	size_t n = retro_serialize_size();
	uint8_t *buf = n ? malloc(n) : NULL;
	char tmp[510];
	FILE *f = NULL;
	int ok;
	uint32_t h = 0;
	OSTime t0 = OSGetSystemTime();
	snprintf(tmp, sizeof(tmp), "%s.new", p);
	ok = buf && retro_serialize(buf, n) && (f = fopen(tmp, "wb")) && fwrite(buf, 1, n, f) == n;
	if (f && fclose(f))
		ok = 0;
	if (ok)
		h = buf_hash(buf, n);
	free(buf);
	if (!ok) {
		if (f)
			remove(tmp);
		blog("STATE save FAILED: %s (%u bytes)", p, (unsigned)n);
		return 0;
	}
	remove(p);	/* rename doesn't replace a file on FAT */
	if (rename(tmp, p)) {
		blog("STATE save FAILED: rename to %s", p);
		return 0;
	}
	cart_state(p, 1);
	blog("STATE saved %s after frame %d: %s (%u bytes, fnv=%08x, %u ms)", what, frame_no, p, (unsigned)n, h,
	     (unsigned)OSTicksToMilliseconds(OSGetSystemTime() - t0));
	mem_hash_line("STATEMEM", "save");
	state_watch = 8;
	snprintf(state_watch_what, sizeof(state_watch_what), "%s", what);
	return 1;
}

int state_save_slot(int slot)
{
	char p[500], what[16];
	state_path(slot, p, sizeof(p));
	snprintf(what, sizeof(what), "save%d", slot);
	return state_save_file(p, what);
}

/* ---- Timing: how finely the two SH-2s take turns (krsched.h: the span scheduler). Fast and
 * accurate: the span scheduler (kr_sched 2) with 512- or 64-cycle quanta, the game's seed pages from the core's table
 * (krsched.c) and of its switches only wonce (kronos_bench timing= / gsched=2 run the same); exact: the
 * 32-cycle lockstep (kr_sched 0). Set before the game's first frame; the seeds again after it (the core's init in
 * that frame clears them) and after every state load (a run from a state then marks the pages a fresh start from
 * that state marks, so a scene replays in the bench hash for hash). ---- */
static char game_product[12];	/* the disc header's product number, "" when unknown */
static int timing_mode = TIMING_EXACT;	/* the running game's: TIMING_FAST, _ACCURATE or _EXACT */
static int timing_q;

const char *player_timing_now(void)
{
	static char s[40];
	if (timing_mode == TIMING_EXACT)
		return timing_labels[timing_mode];
	snprintf(s, sizeof(s), "%s (q %d)", timing_mode == TIMING_FAST ? "Fast" : "Accurate", timing_q);
	return s;
}

static void timing_start(void)
{
	int t = cfg_timing_force >= 0 ? cfg_timing_force : cfg_timing;
	const char *known = kr_sched_game_name(game_product);
	if (t == TIMING_AUTO)
		t = known ? TIMING_FAST : TIMING_ACCURATE;
	timing_mode = t;
	kr_hot_w = 512;
	kr_watch_poll = 1;
	kr_hot_left = 0;
	kr_regcut = kr_wlog = kr_dma_ev = 0;
	kr_wlog_g = 32;
	kr_wl_n = 0;
	if (t == TIMING_EXACT) {
		kr_sched = 0;
		kr_watch_once = 0;
		timing_q = 0;
	} else {
		timing_q = kr_sched_game(game_product, t == TIMING_FAST ? 0 : 64, 0);	/* fast: the table's q */
		if (!timing_q) {	/* not in the table: no seed pages */
			timing_q = t == TIMING_FAST ? 512 : 64;
			kr_sched = 2;
			kr_sched_q = timing_q;
			kr_watch_once = 1;
		}
	}
	blog("timing: %s (setting %s%s), sched %d q %d wonce %d, seeds %s", timing_vals[t], timing_vals[cfg_timing],
	     cfg_timing_force >= 0 ? ", config.txt timing=" : "", kr_sched, kr_sched_q, kr_watch_once,
	     known ? known : "none (not in the table)");
}

/* after the first frame and after a state load: the watched pages back to the seeds, no window of 32-cycle quanta open */
static void timing_reseed(void)
{
	if (kr_sched != 2)
		return;
	kr_hot_left = 0;
	kr_wl_n = 0;
	kr_sched_reseed();
}

static int state_load_file(const char *p, const char *what);

#if !KR_RELEASE	/* diag builds only: the release build has no scene recorder */
/* ---- scene recording (benchmark scenes for kronos_bench): "Record scene" saves a state to
 * scenes/<game>_<n>.state and logs the Saturn pads the core gets from the next frame on; "Stop" writes the log
 * (<game>_<n>.inp, the format of kronos_bench's replay= key, see its key list) and <game>_<n>.txt (build, product
 * number, frames, the bench keys). Only changes are logged, in memory until the stop. A state load or a reset ends
 * the recording first (the log would not fit the state any more); so does closing the game. ---- */
#define SCENE_DIR HOME_DIR "/scenes"
#define REC_MAX 65536
typedef struct { uint32_t frame; uint16_t port, mask; } rec_event;
static rec_event *rec_ev;
static int rec_n, rec_on;
static uint32_t rec_frames, rec_last[SAT_PORTS];
static char rec_base[300], rec_name[40];
/* what a state does not hold: <scene>.state.ext (state_ext.h: backup RAM, the core timing states leave out, the CD audio
 * ring), the BIOS's hash; and MEM hashes every SCENE_CHECK frames, so a replay shows where it left the recording */
#define SCENE_CHECK 300
#define SCENE_CHECKS 512
static uint32_t rec_fc, rec_bios, rec_chk_f[SCENE_CHECKS], rec_chk[SCENE_CHECKS][6];
static int rec_n_chk, rec_ext_ok;
extern uint8_t *BiosRom;
extern volatile int gxr_rec_mark;	/* gxr_replay.c: a small red square on the picture while recording */

int scene_recording(void) { return rec_on; }
const char *scene_name(void) { return rec_name; }
unsigned scene_frames(void) { return rec_frames; }

/* <game>_<n>: the game's file name in lower-case letters and digits, at most 12 of them */
static void scene_tag(char *out, size_t n)
{
	const char *s;
	size_t k = 0;
	for (s = game_name; *s && k < 12 && k + 1 < n; s++)
		if ((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9'))
			out[k++] = *s;
		else if (*s >= 'A' && *s <= 'Z')
			out[k++] = *s - 'A' + 'a';
	if (!k)
		out[k++] = 'g';
	out[k] = 0;
}

int scene_rec_start(void)
{
	char tag[16], p[320];
	struct stat st;
	int i;
	if (rec_on)
		return 1;
	mkdir(SCENE_DIR, 0777);
	scene_tag(tag, sizeof(tag));
	for (i = 1; i < 1000; i++) {
		snprintf(rec_name, sizeof(rec_name), "%s_%d", tag, i);
		snprintf(rec_base, sizeof(rec_base), SCENE_DIR "/%s", rec_name);
		snprintf(p, sizeof(p), "%s.state", rec_base);
		if (stat(p, &st))
			break;
	}
	if (!rec_ev)
		rec_ev = malloc(REC_MAX * sizeof(*rec_ev));
	if (!rec_ev || i == 1000 || !state_save_file(p, "scene")) {
		blog("SCENE record FAILED: %s", rec_ev ? p : "no memory");
		rec_name[0] = 0;
		return 0;
	}
	/* go on from what was written, as the bench will: the .ext beside it (what states leave out), then both loaded
	   back (the recompiler's blocks and the decoded code go, everything else a load sets is set) */
	{
		char e[330], note[160];
		snprintf(e, sizeof(e), "%s.ext", p);
		rec_ext_ok = state_ext_write(e);
		if (!state_load_file(p, "scene")) {
			blog("SCENE record FAILED: the state does not load back");
			rec_name[0] = 0;
			return 0;
		}
		if (rec_ext_ok && state_ext_read(e, note, sizeof(note)) != 1)
			rec_ext_ok = 0;
	}
	rec_fc = YabauseGetFrameCount();
	rec_bios = BiosRom ? hash_bytes(BiosRom, 0x80000) : 0;
	rec_n = rec_n_chk = 0;
	rec_frames = 0;
	rec_last[0] = rec_last[1] = ~0u;	/* the first frame logs both ports */
	rec_on = 1;
	gxr_rec_mark = 1;
	blog("SCENE record %s: started after frame %d (state %s.state, framecount %u, .ext %s)", rec_name, frame_no,
	     rec_base, (unsigned)rec_fc, rec_ext_ok ? "written" : "NOT written");
	return 1;
}

/* before each game frame runs: what the core will read in it */
static void scene_rec_frame(void)
{
	int p;
	if (!rec_on)
		return;
	rec_frames++;
	for (p = 0; p < SAT_PORTS; p++) {
		uint32_t m = sat_to_retro(input_saturn[p]);
		if (m == rec_last[p])
			continue;
		if (rec_n == REC_MAX) {	/* about 18 minutes of a button change every frame */
			rec_frames--;
			scene_rec_stop("log full");
			return;
		}
		rec_ev[rec_n].frame = rec_frames;
		rec_ev[rec_n].port = (uint16_t)p;
		rec_ev[rec_n].mask = (uint16_t)m;
		rec_n++;
		rec_last[p] = m;
	}
}

/* after each recorded frame: the check hashes, and the test pictures (scene_shotevery) */
static void scene_rec_after_frame(void)
{
	if (!rec_on)
		return;
	if (rec_frames % SCENE_CHECK == 0 && rec_n_chk < SCENE_CHECKS) {
		rec_chk_f[rec_n_chk] = rec_frames;
		mem_hashes(rec_chk[rec_n_chk++]);
	}
	if (cfg_scene_shots > 0 && rec_frames % cfg_scene_shots == 0) {
		unsigned w, h, x, y;
		const uint8_t *px;
		char p[340];
		FILE *f;
		gxr_drain();
		px = gxr_ui_snapshot(&w, &h);
		snprintf(p, sizeof(p), "%s_f%05u.ppm", rec_base, (unsigned)rec_frames);
		if (px && (f = fopen(p, "wb"))) {
			fprintf(f, "P6\n%u %u\n255\n", w, h);
			for (y = 0; y < h; y++)
				for (x = 0; x < w; x++)
					fwrite(px + (y * w + x) * 4, 1, 3, f);
			fclose(f);
			blog("SCENE picture %s", p);
		}
	}
}

int scene_rec_stop(const char *why)
{
	char p[320];
	FILE *f;
	int i, ok;
	OSTime t0 = OSGetSystemTime();
	if (!rec_on)
		return 0;
	if (rec_frames && (!rec_n_chk || rec_chk_f[rec_n_chk - 1] != rec_frames) && rec_n_chk < SCENE_CHECKS) {
		rec_chk_f[rec_n_chk] = rec_frames;	/* the last frame too */
		mem_hashes(rec_chk[rec_n_chk++]);
	}
	rec_on = 0;
	gxr_rec_mark = 0;
	snprintf(p, sizeof(p), "%s.inp", rec_base);
	ok = (f = fopen(p, "w")) != NULL;
	if (f) {
		fprintf(f, "# kronos input log 1: <frame> <port> <mask hex>, held until the port's next line (kronos_bench.c)\n");
		fprintf(f, "# %s %s game=%s product=%s state=%s.state\n", PLAYER_VERSION, PLAYER_BUILD, game_name,
			game_product[0] ? game_product : "?", rec_name);
		fprintf(f, "pads %d\n", SAT_PORTS);	/* both ports have a pad (play) */
		fprintf(f, "timing %s\n", timing_vals[timing_mode]);	/* kronos_bench applies it (its timing= key) */
		for (i = 0; i < n_opts; i++)
			fprintf(f, "opt %s=%s\n", opt_key[i], opt_val[i]);
		fprintf(f, "bios %08x\n", (unsigned)rec_bios);
		for (i = 0; i < rec_n; i++)
			fprintf(f, "%u %u %x\n", (unsigned)rec_ev[i].frame, (unsigned)rec_ev[i].port, (unsigned)rec_ev[i].mask);
		for (i = 0; i < rec_n_chk; i++)
			fprintf(f, "check %u %08x %08x %08x %08x %08x %08x\n", (unsigned)rec_chk_f[i], (unsigned)rec_chk[i][0],
				(unsigned)rec_chk[i][1], (unsigned)rec_chk[i][2], (unsigned)rec_chk[i][3], (unsigned)rec_chk[i][4],
				(unsigned)rec_chk[i][5]);
		fprintf(f, "end %u\n", (unsigned)rec_frames);
		ok = fclose(f) == 0;
	}
	snprintf(p, sizeof(p), "%s.txt", rec_base);
	if ((f = fopen(p, "w"))) {
		fprintf(f, "scene=%s\nbuild=%s %s\ngame=%s\nproduct=%s\nframes=%u\nseconds=%.1f\nlines=%d\nended=%s\n",
			rec_name, PLAYER_VERSION, PLAYER_BUILD, game_name, game_product[0] ? game_product : "?",
			(unsigned)rec_frames, rec_frames / 60.0, rec_n, why);
		fprintf(f, "options=");
		for (i = 0; i < n_opts; i++)
			fprintf(f, "%s%s=%s", i ? " " : "", opt_key[i], opt_val[i]);
		fprintf(f, "\ntiming=%s q=%d\nframecount=%u\nstate_ext=%s\nbios_fnv=%08x\nchecks=%d\n", timing_vals[timing_mode],
			timing_q, (unsigned)rec_fc,
			rec_ext_ok ? "written" : "NOT written", (unsigned)rec_bios, rec_n_chk);
		fprintf(f, "files=%s.state %s.state.ext %s.inp (to the bench's states folder, with %s.state.cart if there "
			"is one)\n", rec_name, rec_name, rec_name, rec_name);
		fprintf(f, "bench=loadstate=%s.state replay=%s.inp frames=%u timing=%s\n", rec_name, rec_name,
			(unsigned)rec_frames, timing_vals[timing_mode]);
		if (fclose(f))
			ok = 0;
	} else
		ok = 0;
	blog("SCENE %s %s: %u frames, %d input lines (%s, %u ms)", ok ? "saved" : "write FAILED", rec_name,
	     (unsigned)rec_frames, rec_n, why, (unsigned)OSTicksToMilliseconds(OSGetSystemTime() - t0));
	return ok;
}
#else
int scene_recording(void) { return 0; }
int scene_rec_stop(const char *why) { (void)why; return 0; }
static void scene_rec_frame(void) {}
static void scene_rec_after_frame(void) {}
#endif

/* A state load copies work RAM straight in (memory.c YabLoadStateStream, "OTHR"): the SH-2 cores' decoded
 * instructions (the interpreter's cacheCode) and the recompiler's blocks for the old contents stay in use unless they
 * hear of the writes. Without this, MSHvSF's high work RAM stopped changing after a load in the pause menu (in
 * Cemu). SH2WriteNotify tells both CPUs (sys/sh2/src/sh2core.c); then every block goes as well. */
extern void *MSH2;
extern void SH2WriteNotify(void *context, uint32_t start, uint32_t length);
extern void krblk_flush_all(void) __attribute__((weak));

static void code_after_load(void)
{
	SH2WriteNotify(MSH2, 0x06000000, 0x100000);	/* high work RAM */
	SH2WriteNotify(MSH2, 0x00200000, 0x100000);	/* low work RAM */
	if (krblk_flush_all)
		krblk_flush_all();
}

static int state_load_file(const char *p, const char *what)
{
	FILE *f = fopen(p, "rb");
	long n;
	uint8_t *buf;
	int ok;
	uint32_t h = 0;
	scene_rec_stop("state load");
	if (!f) {
		blog("STATE load FAILED: no %s", p);
		return 0;
	}
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	buf = n > 0 ? malloc(n) : NULL;
	ok = buf && fread(buf, 1, n, f) == (size_t)n;
	fclose(f);
	if (ok) {
		h = buf_hash(buf, n);
		ok = retro_unserialize(buf, n);
	}
	free(buf);
	if (ok) {
		cart_state(p, 0);
		code_after_load();
		timing_reseed();
		gxr_bench_after_loadstate();	/* VDP RAM was replaced behind the recorder's back */
	}
	blog("STATE %s %s after frame %d: %s (%ld bytes, fnv=%08x)", what, ok ? "loaded" : "load FAILED", frame_no, p, n, h);
	if (ok) {
		mem_hash_line("STATEMEM", "load");
		state_watch = 8;
		snprintf(state_watch_what, sizeof(state_watch_what), "%s", what);
	}
	return ok;
}

int state_load_slot(int slot)
{
	char p[500], what[16];
	state_path(slot, p, sizeof(p));
	snprintf(what, sizeof(what), "load%d", slot);
	if (!state_slot_used(slot)) {
		blog("STATE load: no state in slot %d", slot);
		return 0;
	}
	return state_load_file(p, what);
}

void player_reset_game(void)
{
	scene_rec_stop("reset");
	bup_flush(1, "reset");	/* the core loads the backup RAM file again at a reset */
	retro_reset();
	blog("game: reset");
}

int player_running(void)
{
	static int gone;
	if (!gone && !WHBProcIsRunning()) {
		gone = 1;
		gxr_freeze();	/* no GX2 drawing while the system takes the foreground */
	}
	return !gone;
}

/* ---- the cartridge for a game: the core applies its own game database (yinit.auto_cart); the setting is for the
 * games outside it ---- */
static const char *cart_option(int g)
{
	(void)g;
	if (!strcmp(cfg_cart, "1M_ram"))
		return "1M_extended_ram";
	if (!strcmp(cfg_cart, "4M_ram"))
		return "4M_extended_ram";
	return "none";
}

/* ---- one game, until the player leaves it ---- */
enum { END_TO_LIST, END_QUIT_MENU, END_QUIT_COMBO, END_EXIT_FRAMES, END_SYSTEM, END_LOAD_FAILED };
static const char *const end_names[] = { "back to the game list", "pause menu quit", "minus+plus", "exit_frames", "system", "load failed" };
#if !KR_RELEASE
static int exit_frames_left;	/* exit_frames counts game frames over the whole launch */
#endif

/* the Saturn's product number from the disc header (yabause/src/utils gameinfo.c: only while no game is loaded) */
typedef struct {
	char system[17], company[17], itemnum[11], version[7], date[11], cdinfo[9], region[11], peripheral[17], gamename[113];
} game_info;
extern int GameInfoFromPath(const char *filename, game_info *info);

/* the frame pacing and its 600-frame window (play's loop) */
struct pace {
	OSTime period, next_due, t_win;
	uint32_t prev_all, win_frames, win_late, under0;
	uint64_t work_us, win_work_us;
	double fps;
	int held;
};

/* the disc's product number, the cartridge the core's list or the setting gives it */
static void play_identify(int g)
{
	const char *cart_known, *cart_title = NULL;
	static game_info gi;

	memset(&gi, 0, sizeof(gi));
	if (GameInfoFromPath(games[g], &gi) && !strncmp(gi.system, "SEGA SEGASATURN", 15)) {
		gi.itemnum[10] = 0;
		cart_known = cart_db_lookup(gi.itemnum, &cart_title);
		snprintf(game_product, sizeof(game_product), "%s", gi.itemnum);
		while (game_product[0] && game_product[strlen(game_product) - 1] == ' ')
			game_product[strlen(game_product) - 1] = 0;
	} else {
		gi.itemnum[0] = 0;
		game_product[0] = 0;
		cart_known = "none";
	}
	set_opt("kronos_addon_cartridge", cart_option(g));
	blog("game: %s product %s, cartridge %s%s%s, setting %s (option %s)", games[g], gi.itemnum[0] ? gi.itemnum : "?",
	     cart_title ? cart_known : "not in the core's list", cart_title ? " by the core's list: " : "",
	     cart_title ? cart_title : "", cfg_cart, cart_option(g));
}

/* the loading screen's failure page: until A, or 5 s for autostart (test runs go on to the game list) */
static void play_failed(int why, const char *detail)
{
	load_screen_failed(why, detail, cfg_autostart[0] ? 5000 : 0);
}

/* the game's file opens and a .cue's tracks are there; else the failure page and 0 */
static int play_disc_ok(int g)
{
	char missing[128] = "";
	int why = load_disc_check(games[g], missing, sizeof(missing));
	if (why == LOAD_OK)
		return 1;
	blog("ERROR %s: %s %s", games[g], why == LOAD_NO_DISC ? "does not open" : "track file missing:", missing);
	play_failed(why, why == LOAD_NO_DISC ? NULL : missing);
	return 0;
}

/* load the game and run its first frame; 0 when the load failed */
static int play_load(int g, struct pace *pc)
{
	struct retro_game_info info;
	struct retro_system_av_info av;
	OSTime t0;

	frame_no = -1;
	dupes = pictures = 0;
	audio_frames = 0;
	ahash = 0x811c9dc5u;
	state_watch = 0;
	bup_recover();
	bup_last = bup_dirty_since = 0;
	memset(&info, 0, sizeof(info));
	info.path = games[g];
	t0 = OSGetSystemTime();
	if (!retro_load_game(&info)) {
		blog("ERROR load failed: %s", games[g]);
		play_failed(bios_find(NULL, 0) ? LOAD_CORE : LOAD_NO_BIOS, NULL);
		return 0;
	}
	load_screen_stage(LOAD_STARTING);
	retro_get_system_av_info(&av);
	pc->fps = av.timing.fps > 1.0 ? av.timing.fps : 60.0;
	blog("loaded %s in %u ms: %ux%u fps=%.3f rate=%.0f fsraw=%d", names[g], (unsigned)OSTicksToMilliseconds(OSGetSystemTime() - t0),
	     av.geometry.base_width, av.geometry.base_height, pc->fps, av.timing.sample_rate, wiiu_fsraw_state);
	/* both Saturn ports: a standard digital pad */
	retro_set_controller_port_device(0, RETRO_DEVICE_JOYPAD);
	retro_set_controller_port_device(1, RETRO_DEVICE_JOYPAD);
	/* the speed switches at kronos_bench's defaults */
	kr_scu_idle = 1;
	kr_scsp_sync = 1;
	kr_scsp_miss = 0;

	timing_start();

	/* the first frame: the core runs YabauseInit in it (a state loaded before it is wiped); the loading note stays
	   up until the game's own pictures come */
	gxr_bench_frame(1);
	retro_run();
	frame_no = 1;
	load_screen_stage(LOAD_FIRST_FRAME);
	timing_reseed();
	blog("machine: cartridge %s, backup RAM %u bytes, region %s, clock %s", cart_name(), (unsigned)backup_file_size,
	     retro_get_region() == RETRO_REGION_PAL ? "PAL" : "NTSC", cfg_fixedtime ? "fixed (test)" : "the console's");
	ui_hide();
	input_swallow_held();	/* the A that chose the game */
	pc->prev_all = input_all;
#if !KR_RELEASE	/* diag builds: test_loadstate */
	if (cfg_loadstate[0]) {
		char p[500];
		snprintf(p, sizeof(p), HOME_DIR "/states/%s", cfg_loadstate);
		state_load_file(p, "test");
	}
#endif
	return 1;
}

/* the controls before a frame: system, quit combo, pause menu, state slots, scene recorder; END_* or -1 */
static int play_input(int g, struct pace *pc)
{
	uint32_t pressed;
	int end = -1;

	if (!player_running())
		return END_SYSTEM;
	input_read();
	pressed = input_all & ~pc->prev_all;
	pc->prev_all = input_all;
	if (input_quit_hold >= 60)
		return END_QUIT_COMBO;
	if (pressed & PB_HOME) {
		int r;
		bup_flush(1, "pause menu");
		r = menu_ingame(names[g]);
		if (r == MENU_TO_LIST)
			end = END_TO_LIST;
		else if (r == MENU_QUIT)
			end = !player_running() ? END_SYSTEM : END_QUIT_MENU;
		if (end >= 0)
			return end;
		pc->prev_all = input_all;	/* the button that closed the menu is not a new press */
		input_swallow_held();
		input_read();
		pc->held = 1;
	}
	if ((input_all & PB_MINUS) && (pressed & PB_L))
		state_save_slot(1);
	if ((input_all & PB_MINUS) && (pressed & PB_R))
		state_load_slot(1);
#if !KR_RELEASE
	if ((input_all & PB_MINUS) && (pressed & PB_ZL)) {	/* record scene / stop */
		if (scene_recording())
			scene_rec_stop("minus+ZL");
		else
			scene_rec_start();
		pc->held = 1;	/* the state or log write is not the game being late */
	}
#endif
	if (pc->held) {	/* after the pause menu: the clock moved on, that is not the game being late */
		pc->held = 0;
		pc->next_due = OSGetSystemTime() + pc->period;
	}
	return -1;
}

/* one emulated frame, its time without the wait for the audio clock; paced by a timer without AX */
static void play_run_frame(struct pace *pc)
{
	uint32_t us, waited0;
	OSTime t0, t1;

	scene_rec_frame();
	waited0 = audio_ax_waited_ms;
	gxr_bench_frame((uint32_t)frame_no + 1);
	t0 = OSGetSystemTime();
	retro_run();
	t1 = OSGetSystemTime();
	frame_no++;
	/* the emulation's own time for the frame: without the wait for the audio clock */
	us = (uint32_t)OSTicksToMicroseconds(t1 - t0);
	us -= (audio_ax_waited_ms - waited0) * 1000u < us ? (audio_ax_waited_ms - waited0) * 1000u : us;
	pc->work_us += us;
	pc->win_work_us += us;
	pc->win_frames++;
	if (us > (uint32_t)(1e6 / pc->fps))
		pc->win_late++;
	if (!audio_ok) {	/* no AX: a timer paces the frames, without catching up after a slow stretch */
		OSTime now = OSGetSystemTime();
		if (now < pc->next_due)
			OSSleepTicks(pc->next_due - now);
		else if (now - pc->next_due > 4 * pc->period)
			pc->next_due = now;
		pc->next_due += pc->period;
	}
}

/* after a frame: backup RAM, diag hashes, the scene recorder, the PACE window; END_EXIT_FRAMES or -1 */
static int play_after_frame(struct pace *pc)
{
	int end = -1;

	if (BupRamWritten) {
		OSTime now = OSGetSystemTime();
		if (!bup_dirty_since)
			bup_dirty_since = now;
		if (now - bup_dirty_since >= (OSTime)OSSecondsToTicks(BUP_SETTLE_S))
			bup_flush(0, "in game");
	}
#if !KR_RELEASE	/* diag builds: memory hashes in the log */
	if (cfg_hash_every && frame_no % cfg_hash_every == 0) {
		mem_hash_line("MEM", game_name);
		blog("FRAME %s f=%d ahash=%08x audio_frames=%u", game_name, frame_no, ahash, (unsigned)audio_frames);
	}
#endif
	scene_rec_after_frame();
#if !KR_RELEASE	/* diag builds: the memory hashes of the 8 frames after a save or load */
	if (state_watch > 0) {
		char w[40];
		snprintf(w, sizeof(w), "%s +%d", state_watch_what, 9 - state_watch);
		mem_hash_line("STATEHASH", w);
		state_watch--;
	}
#endif
	if (pc->win_frames >= 600) {
		double secs = OSTicksToMicroseconds(OSGetSystemTime() - pc->t_win) / 1e6;
		blog("PACE %s f=%d frames=%u fps=%.2f late=%u work_ms=%.2f underruns=%u", game_name, frame_no,
		     (unsigned)pc->win_frames, pc->win_frames / secs, (unsigned)pc->win_late, pc->win_work_us / 1000.0 / pc->win_frames,
		     (unsigned)(audio_ax_underruns_total - pc->under0));
		pc->t_win = OSGetSystemTime();
		pc->win_frames = pc->win_late = 0;
		pc->win_work_us = 0;
		pc->under0 = audio_ax_underruns_total;
	}
#if !KR_RELEASE	/* diag builds: exit_frames */
	if (exit_frames_left > 0 && --exit_frames_left == 0)
		end = END_EXIT_FRAMES;
#endif
	return end;
}

static int play(int g)
{
	struct pace pc;
	int end = -1;

	memset(&pc, 0, sizeof(pc));
	snprintf(game_name, sizeof(game_name), "%s", names[g]);
	settings_load_game(g);
	load_screen_game(names[g], games[g]);
	load_screen_stage(LOAD_READING);
	if (!play_disc_ok(g))
		return END_LOAD_FAILED;
	play_identify(g);
	if (!play_load(g, &pc))
		return END_LOAD_FAILED;

	pc.period = (OSTime)(OSSecondsToTicks(1) / pc.fps);
	pc.t_win = OSGetSystemTime();
	pc.next_due = pc.t_win + pc.period;
	pc.under0 = audio_ax_underruns_total;

	while (end < 0) {
		end = play_input(g, &pc);
		if (end >= 0)
			break;
		play_run_frame(&pc);
		end = play_after_frame(&pc);
	}
	scene_rec_stop("game closes");
	blog("PACE_TOTAL %s frames=%d work_ms=%.2f dupes=%u pictures=%u audio_samples=%u", game_name, frame_no,
	     frame_no ? pc.work_us / 1000.0 / frame_no : 0.0, dupes, pictures, (unsigned)audio_frames);
	if (end != END_SYSTEM)
		bup_flush(1, "game closes");
	retro_unload_game();	/* the core writes the backup RAM file here too */
	blog("game: closed %s (%s)", names[g], end_names[end]);
	return end;
}

/* ---- leaving (as kronos_bench's bench_wiiu_finish): stop GX2 drawing, ask for
 * the Wii U Menu (or a restart), serve ProcUI until it says exit, then shut GX2 down on its thread, then AX ---- */
static void leave(int system_exit, int relaunch)
{
	int k, last = -1;
	gxr_freeze();
	blog("EXIT gx frozen");
	if (!system_exit) {
		if (relaunch) {
			SYSRelaunchTitle(0, NULL);
			blog("EXIT SYSRelaunchTitle called");
		} else {
			SYSLaunchMenu();
			blog("EXIT SYSLaunchMenu called");
		}
		blog("CEMU_RUN_DONE");	/* Cemu has no Wii U Menu to go to: the test driver stops it here */
		for (k = 0; ; k++) {
			ProcUIStatus st = ProcUIProcessMessages(TRUE);
			if ((int)st != last) {
				blog("EXIT procui status %d after %d ms", (int)st, k * 50);
				last = (int)st;
			}
			if (st == PROCUI_STATUS_EXITING)
				break;
			if (st == PROCUI_STATUS_RELEASE_FOREGROUND)
				ProcUIDrawDoneRelease();
			OSSleepTicks(OSMillisecondsToTicks(50));
		}
		blog("EXIT procui exiting");
	}
	gxr_final_shutdown();
	if (audio_ok) {
		audio_ax_shutdown();
		blog("EXIT AX down");
	}
}

#define RELAUNCH_NOTE HOME_DIR "/relaunch.txt"

/* the core's version (libretro library_version, "v2.7.0 ..."), for the splash */
static const char *core_version(void)
{
	struct retro_system_info si;
	memset(&si, 0, sizeof(si));
	retro_get_system_info(&si);
	return si.library_version ? si.library_version : "";
}

int main(int argc, char **argv)
{
	const char *exit_path = "launcher HOME";
	char message[200] = "";
	int i, system_exit = 0, relaunch = 0, relaunched = 0;
	struct stat st;
	(void)argc;
	(void)argv;

	WHBProcInit();
	log_wiiu_open();
	read_config();
#if !KR_RELEASE
	if (cfg_netwait > 0)
		log_wiiu_net(cfg_netwait);
#endif
	blog("kronos player start: %s build=%s commit=%s main=%08x", PLAYER_RELEASE, PLAYER_BUILD, PLAYER_COMMIT, (unsigned)(uintptr_t)main);
	for (i = 0; i < n_cfg_note; i++)
		blog("%s", cfg_note[i]);
	mkdir("fs:/vol/external01/wiiu", 0777);
	mkdir(HOME_DIR, 0777);
	mkdir(HOME_DIR "/games", 0777);
	mkdir(sys_dir, 0777);
	mkdir(save_dir, 0777);
	mkdir(HOME_DIR "/saves/kronos", 0777);
	mkdir(HOME_DIR "/saves/kronos/saturn", 0777);
	mkdir(HOME_DIR "/states", 0777);
	mkdir(HOME_DIR "/gamecfg", 0777);
	/* "Back to the game list" restarted the app: the list, not the autostart game */
	if (!stat(RELAUNCH_NOTE, &st)) {
		remove(RELAUNCH_NOTE);
		blog("relaunch: back to the game list (no autostart)");
		cfg_autostart[0] = 0;
		relaunched = 1;
	}

	/* the core's options: kronos_bench's defaults, the recompiler, then config.txt's kronos_ keys (read above) win */
	{
		static const char *const def[][2] = {
			{ "kronos_skipframe", "0" }, { "kronos_sh2core", "12" }, { "kronos_force_hle_bios", "disabled" },
			{ "kronos_use_beetle_saves", "disabled" }, { "kronos_multitap_port1", "disabled" },
			{ "kronos_multitap_port2", "disabled" },
		};
		for (i = 0; i < (int)(sizeof(def) / sizeof(def[0])); i++)
			if (!get_opt(def[i][0]))
				set_opt(def[i][0], def[i][1]);
	}
	settings_load_global();
	input_init();
#if !KR_RELEASE	/* diag builds: test_input, exit_frames */
	if (cfg_test_input[0])
		input_load_script(cfg_test_input);
	exit_frames_left = cfg_exit_frames;
#endif

	codegen_wiiu_register();	/* the recompiler's code memory; this thread runs the emulation */
	retro_set_environment(environment);
	retro_set_video_refresh(video_refresh);
	retro_set_audio_sample(audio_sample);
	retro_set_audio_sample_batch(audio_batch);
	retro_set_input_poll(input_poll);
	retro_set_input_state(input_state);
	retro_init();

	/* HOME opens our own menu: the system's HOME overlay would need GX2 released by the render thread (core 0)
	 * while ProcUI calls back on this one */
	OSEnableHomeButtonMenu(FALSE);
	/* the GX2 renderer's thread, up before any game: the menus need a screen */
	gxr_set_log(gxr_line);
	gxr_bench_options(1, 0, NULL, "player");
	gxr_bench_bitmap_ls(cfg_bmp_ls);
	render_ok = gxr_start();
	blog("render thread %s", render_ok ? "started" : "FAILED");
	if (cfg_audio) {
		audio_ok = audio_ax_init();
		audio_ax_pace = 1;	/* the audio clock paces the emulation */
	}
	blog("audio: AX %s", audio_ok ? "up, pacing by the audio clock" : "off (timer pacing)");
	/* the splash: at a start from the Wii U Menu, not after a restart to the game list nor for autostart (tests) */
	if (render_ok && cfg_splash && !relaunched && !cfg_autostart[0])
		splash_show(core_version());

	{
		int g = menu_launcher(cfg_autostart, message), end;
		if (g < 0) {
			system_exit = !player_running();
			exit_path = system_exit ? "system" : "launcher HOME";
		} else {
			end = play(g);
			if (end == END_LOAD_FAILED || end == END_TO_LIST) {
				/* one game per launch: back to the list through a restart */
				FILE *f = fopen(RELAUNCH_NOTE, "w");
				if (f) {
					fprintf(f, "list\n");
					fclose(f);
				}
				relaunch = 1;
			}
			system_exit = end == END_SYSTEM;
			exit_path = end_names[end];
		}
	}
	retro_deinit();
	blog("PLAYER_DONE exit=%s%s", exit_path, relaunch ? " (relaunch to the game list)" : "");
	if (relaunch)
		blog("PLAYER_RELAUNCH");
	leave(system_exit, relaunch);
	blog("PLAYER_EXIT clean (ProcUI done, GX2 and AX down)");
	log_wiiu_close();
	WHBProcShutdown();
	return 0;
}
