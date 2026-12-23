/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U player; see yabause/COPYING) */
/*
 * Kronos Wii U player menus: the launcher (game list, help page, per-game settings, Controls page) and the pause
 * menu, drawn with ui/ui.c and shown by the GX2 renderer's thread, plus the two settings files.
 * From the Yabause Wii U player.
 *
 *   sd:/wiiu/kronos/settings.txt        all games:  padmap=shared|separate
 *   sd:/wiiu/kronos/gamecfg/<game>.txt  one game:   cart=auto|none|1M_ram|4M_ram (auto: the core's game database),
 *                                                   timing=auto|fast|accurate|exact (player_int.h)
 *   sd:/wiiu/kronos/last.txt            the game started last (the launcher opens on it)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include "player_int.h"
#include "ui/ui.h"

char cfg_cart[16] = "auto";
int cfg_timing = TIMING_AUTO;
int cfg_splash = 0;	/* the Wii U Menu loading picture (make_art.py) is the one splash; splash=1: this one too */
const char *const timing_vals[TIMING_N] = { "auto", "fast", "accurate", "exact" };
const char *const timing_labels[TIMING_N] = { "Auto", "Fast", "Accurate (64)", "Exact (lockstep)" };

/* the menus' buttons: every controller (and the test script) */
uint32_t input_ui(void)
{
	static const struct { uint32_t pb, ui; } m[] = {
		{ PB_UP, UI_B_UP }, { PB_DOWN, UI_B_DOWN }, { PB_LEFT, UI_B_LEFT }, { PB_RIGHT, UI_B_RIGHT },
		{ PB_A, UI_B_A }, { PB_B, UI_B_B }, { PB_X, UI_B_X }, { PB_Y, UI_B_Y }, { PB_L, UI_B_L }, { PB_R, UI_B_R },
		{ PB_ZL, UI_B_ZL }, { PB_ZR, UI_B_ZR }, { PB_PLUS, UI_B_PLUS }, { PB_MINUS, UI_B_MINUS },
		{ PB_HOME, UI_B_HOME },
	};
	uint32_t b = 0;
	unsigned i;
	input_read();
	for (i = 0; i < sizeof(m) / sizeof(m[0]); i++)
		if (input_all & m[i].pb)
			b |= m[i].ui;
	return b;
}

/* ---- settings files: one key=value per file is all they hold so far ---- */
static int file_get(const char *path, const char *key, char *out, size_t n)
{
	char line[200];
	FILE *f = fopen(path, "r");
	size_t kl = strlen(key);
	int found = 0;
	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f)) {
		char *e;
		if (strncmp(line, key, kl) || line[kl] != '=')
			continue;
		for (e = line + strlen(line); e > line && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '); e--)
			e[-1] = 0;
		snprintf(out, n, "%s", line + kl + 1);
		found = 1;
	}
	fclose(f);
	return found;
}

/* written next to the old file, then renamed over it; a failed write keeps the old file. The file's other keys stay
   (gamecfg holds cart= and timing=). */
static void file_put(const char *path, const char *key, const char *val)
{
	char tmp[420], keep[8][200], line[200];
	FILE *f;
	int bad, n = 0, i;
	size_t kl = strlen(key);
	if ((f = fopen(path, "r"))) {
		while (n < 8 && fgets(line, sizeof(line), f)) {
			if (line[0] == '#' || !strchr(line, '=') || (!strncmp(line, key, kl) && line[kl] == '='))
				continue;
			line[strcspn(line, "\r\n")] = 0;
			snprintf(keep[n++], sizeof(keep[0]), "%s", line);
		}
		fclose(f);
	}
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	if (!(f = fopen(tmp, "w"))) {
		blog("settings: can't write %s", tmp);
		return;
	}
	fprintf(f, "# Kronos Wii U settings (written by the menu)\n");
	for (i = 0; i < n; i++)
		fprintf(f, "%s\n", keep[i]);
	fprintf(f, "%s=%s\n", key, val);
	bad = ferror(f);
	if (fclose(f) || bad) {
		remove(tmp);
		blog("settings: writing %s failed, the old file stays", tmp);
		return;
	}
	remove(path);	/* rename doesn't replace a file on FAT */
	if (rename(tmp, path))
		blog("settings: rename to %s failed", path);
	else
		blog("settings: saved %s (%s=%s)", path, key, val);
}

void settings_load_global(void)
{
	char v[32];
	pads_padmap = 0;
	if (file_get(HOME_DIR "/settings.txt", "padmap", v, sizeof(v)))
		pads_padmap = !strcmp(v, "separate");
	cfg_splash = 0;
	if (file_get(HOME_DIR "/settings.txt", "splash", v, sizeof(v)))
		cfg_splash = atoi(v) != 0;
	blog("settings: loaded settings.txt: padmap=%s splash=%d", pads_padmap ? "separate" : "shared", cfg_splash);
}

#define N_CART 4
static const char *const cart_vals[N_CART] = { "auto", "none", "1M_ram", "4M_ram" };
static const char *const cart_labels[N_CART] = { "Auto", "None", "1 MB RAM cartridge", "4 MB RAM cartridge" };

static void game_cfg_path(int g, char *out, size_t n)
{
	snprintf(out, n, HOME_DIR "/gamecfg/%s.txt", names[g]);
}

void settings_load_game(int g)
{
	char path[500], v[32];
	int i, found;
	snprintf(cfg_cart, sizeof(cfg_cart), "auto");
	cfg_timing = TIMING_AUTO;
	game_cfg_path(g, path, sizeof(path));
	found = file_get(path, "cart", v, sizeof(v));
	if (found)
		for (i = 0; i < N_CART; i++)
			if (!strcmp(v, cart_vals[i]))
				snprintf(cfg_cart, sizeof(cfg_cart), "%s", cart_vals[i]);
	if (file_get(path, "timing", v, sizeof(v))) {
		found = 1;
		for (i = 0; i < TIMING_N; i++)
			if (!strcmp(v, timing_vals[i]))
				cfg_timing = i;
	}
	blog("settings: loaded gamecfg/%s.txt: cart=%s timing=%s%s", names[g], cfg_cart, timing_vals[cfg_timing],
	     found ? "" : " (no file, default)");
}

/* ---- menu loop helpers ---- */
#define MENU_KEYS (UI_B_A | UI_B_B | UI_B_X | UI_B_Y | UI_B_LEFT | UI_B_RIGHT | UI_B_HOME | UI_B_PLUS | UI_B_MINUS)
static int app_quit;	/* the system is closing the app */

/* draws m and waits for a key it doesn't handle itself (moving the selection redraws).
 * lr_pages: Left/Right move a page (the launcher); otherwise they are returned (they change a value). */
static uint32_t menu_wait(ui_menu *m, int dim, int lr_pages)
{
	int sel = -1, top = -1;
	for (;;) {
		uint32_t pressed;
		if (!player_running()) {
			app_quit = 1;
			return UI_B_HOME;
		}
		pressed = ui_input(input_ui());
		if (lr_pages) {
			if (pressed & UI_B_LEFT)
				pressed |= UI_B_L;
			if (pressed & UI_B_RIGHT)
				pressed |= UI_B_R;
			pressed &= ~(UI_B_LEFT | UI_B_RIGHT);
		}
		pressed = ui_menu_nav(m, pressed);
		if (m->sel != sel || m->top != top) {
			ui_draw_menu(m, dim);
			ui_show();
			sel = m->sel;
			top = m->top;
		}
		if (pressed & MENU_KEYS)
			return pressed;
		OSSleepTicks(OSMillisecondsToTicks(16));
	}
}

void menu_hold(int ms)
{
	const OSTime end = OSGetSystemTime() + OSMillisecondsToTicks(ms > 0 ? ms : 0);
	ui_input_reset(input_ui());
	while (player_running()) {
		if (ui_input(input_ui()) & (UI_B_A | UI_B_B))
			break;
		if (ms > 0 && OSGetSystemTime() >= end)
			break;
		OSSleepTicks(OSMillisecondsToTicks(16));
	}
}

/* a page of plain text (ui_draw_page draws its panel) */
#define PAGE_X 40
#define PAGE_Y 24
#define PAGE_W (UI_W - 2 * PAGE_X)
#define PAGE_H (UI_H - 2 * PAGE_Y)

/* ---- help page: what goes where when the BIOS or the games are missing ---- */
static void help_draw(int have_bios, const char *bios_name)
{
	char line[200];
	int y = PAGE_Y + 62;
	ui_draw_page("Kronos needs a BIOS and a game", "A: look again   HOME: quit to the Wii U Menu");
	ui_text(PAGE_X + 24, y, "Sega Saturn BIOS", UI_ACCENT, 0);
	if (have_bios)
		snprintf(line, sizeof(line), "found: %s", bios_name);
	else
		snprintf(line, sizeof(line), "MISSING");
	ui_text(PAGE_X + 300, y, line, have_bios ? UI_TEXT : UI_WARN, 0);
	y += 28;
	ui_text(PAGE_X + 24, y, "Put the BIOS file on the SD card in the folder", UI_TEXT, 0);
	y += 24;
	ui_text(PAGE_X + 48, y, HOME_DIR_SHOWN "/system/", UI_WARN, 0);
	y += 24;
	ui_text(PAGE_X + 24, y, "named mpr-17933.bin or saturn_bios.bin.", UI_TEXT, 0);
	y += 40;
	ui_text(PAGE_X + 24, y, "Games", UI_ACCENT, 0);
	if (n_games)
		snprintf(line, sizeof(line), "found: %d", n_games);
	else
		snprintf(line, sizeof(line), "NONE FOUND");
	ui_text(PAGE_X + 300, y, line, n_games ? UI_TEXT : UI_WARN, 0);
	y += 28;
	ui_text(PAGE_X + 24, y, "Put disc images on the SD card in the folder", UI_TEXT, 0);
	y += 24;
	ui_text(PAGE_X + 48, y, HOME_DIR_SHOWN "/games/", UI_WARN, 0);
	y += 24;
	ui_text(PAGE_X + 24, y, "as .cue with its .bin / .iso track files next to it, or as .chd.", UI_TEXT, 0);
	y += 24;
	ui_text(PAGE_X + 24, y, "A folder per game is fine (one level).", UI_TEXT, 0);
	y += 40;
	ui_text(PAGE_X + 24, y, "Then press A, or start Kronos again.", UI_FAINT, 0);
	ui_show();
}

/* 1: ready (BIOS and games found), 0: quit */
static int help_page(void)
{
	char bios[40] = "";
	int have = bios_find(bios, sizeof(bios));
	blog("launcher: help page (bios %s, %d games)", have ? bios : "MISSING", n_games);
	help_draw(have, bios);
	ui_input_reset(input_ui());
	for (;;) {
		uint32_t k;
		if (!player_running()) {
			app_quit = 1;
			return 0;
		}
		k = ui_input(input_ui());
		if (k & UI_B_HOME)
			return 0;
		if (k & UI_B_A) {
			games_scan();
			have = bios_find(bios, sizeof(bios));
			blog("launcher: looked again (bios %s, %d games)", have ? bios : "MISSING", n_games);
			if (have && n_games)
				return 1;
			help_draw(have, bios);
		}
		OSSleepTicks(OSMillisecondsToTicks(16));
	}
}

/* ---- per-game settings ---- */
static void page_game_settings(int g)
{
	ui_item items[3];
	ui_menu m;
	char path[500];
	int cur = 0, i, dirty = 0, tim, tim_dirty = 0;
	settings_load_game(g);
	for (i = 0; i < N_CART; i++)
		if (!strcmp(cfg_cart, cart_vals[i]))
			cur = i;
	tim = cfg_timing;
	memset(&m, 0, sizeof(m));
	m.title = "Settings for this game";
	m.subtitle = names[g];
	m.footer = "Left/Right: change   B: back";
	m.items = items;
	m.n = 3;
	for (;;) {
		uint32_t k;
		memset(items, 0, sizeof(items));
		items[0].label = "Cartridge";
		items[0].kind = UI_ITEM_CHOICE;
		items[0].help = "The RAM cartridge in the Saturn's slot. Games in the core's list (by the disc's product "
				"number) always get theirs; this is for all other games (Auto: none). Used at the next start.";
		snprintf(items[0].value, sizeof(items[0].value), "%s", cart_labels[cur]);
		items[1].label = "Timing";
		items[1].kind = UI_ITEM_CHOICE;
		items[1].help = "How finely the Saturn's two CPUs take turns. Fast (512 cycles, 128 for MSHvSF): about 20 % "
				"quicker, the default for NiGHTS, Contra, Sonic R and MSHvSF (Auto). Accurate (64): Auto for other games. "
				"Exact (lockstep): the original timing, slowest. Used at the next start.";
		snprintf(items[1].value, sizeof(items[1].value), "%s", timing_labels[tim]);
		items[2].label = "Back";
		items[2].help = "";
		ui_draw_menu(&m, 0);
		ui_show();
		k = menu_wait(&m, 0, 0);
		if (app_quit || (k & (UI_B_B | UI_B_HOME)) || ((k & UI_B_A) && m.sel == 2))
			break;
		if (m.sel == 0 && (k & (UI_B_LEFT | UI_B_RIGHT | UI_B_A))) {
			cur = (k & UI_B_LEFT) ? (cur + N_CART - 1) % N_CART : (cur + 1) % N_CART;
			dirty = 1;
		}
		if (m.sel == 1 && (k & (UI_B_LEFT | UI_B_RIGHT | UI_B_A))) {
			tim = (k & UI_B_LEFT) ? (tim + TIMING_N - 1) % TIMING_N : (tim + 1) % TIMING_N;
			tim_dirty = 1;
		}
	}
	game_cfg_path(g, path, sizeof(path));
	if (dirty)
		file_put(path, "cart", cart_vals[cur]);
	if (tim_dirty)
		file_put(path, "timing", timing_vals[tim]);
	if (dirty || tim_dirty)
		settings_load_game(g);
}

/* ---- Controls page: the mapping, who is which player, what is connected ---- */
static void controls_draw(void)
{
	char line[200];
	int y = PAGE_Y + 54, i, x;
	ui_draw_page("Controls", "Left/Right: change who is player 1   B: back");
	ui_text(PAGE_X + 24, y, "Saturn pad", UI_ACCENT, 0);
	ui_text(PAGE_X + 150, y, "D-pad", UI_TEXT, 0);
	for (i = 4, x = PAGE_X + 262; i < pad_map_n; i++, x += 50)
		ui_text(x, y, pad_map[i].saturn, UI_TEXT, 0);
	y += 24;
	ui_text(PAGE_X + 24, y, "Controller", UI_ACCENT, 0);
	ui_text(PAGE_X + 150, y, "D-pad/stick", UI_TEXT, 0);
	for (i = 4, x = PAGE_X + 262; i < pad_map_n; i++, x += 50)
		ui_text(x, y, pad_map[i].wiiu, UI_WARN, 0);
	y += 24;
	ui_text(PAGE_X + 24, y, "The same on the GamePad, Pro Controller and Classic Controller (Pro).", UI_FAINT, 0);
	y += 24;
	ui_text(PAGE_X + 24, y, "HOME: menu.   - with L / R: save / load state 1.   - with + (hold): quit.", UI_FAINT, 0);
	y += 34;
	ui_rect(PAGE_X + 10, y - 4, PAGE_W - 20, 30, UI_SEL);
	ui_text(PAGE_X + 24, y, "Player 1 is", UI_TEXT, 0);
	snprintf(line, sizeof(line), "< %s >", pads_padmap ? "the GamePad alone" : "the GamePad and controller 1");
	ui_text(PAGE_X + PAGE_W - 24 - ui_text_width(line, 0), y, line, UI_ACCENT, 0);
	y += 32;
	ui_text_fit(PAGE_X + 24, y, PAGE_W - 48,
		    pads_padmap ? "The first Pro or Classic Controller is player 2 (GamePad + one controller)."
			       : "The first Pro or Classic Controller is also player 1; the second is player 2.", UI_FAINT, 0);
	y += 34;
	ui_text(PAGE_X + 24, y, "Connected", UI_ACCENT, 0);
	{	/* the controller types detected, by name and channel */
		char det[200];
		int len = 0;
		for (i = 0; i < PAD_DEVS; i++) {
			if (!pad_devs[i].type)
				continue;
			if (i == 0)
				len += snprintf(det + len, sizeof(det) - len, "GamePad");
			else
				len += snprintf(det + len, sizeof(det) - len, "%s%d: %s", len ? ",  " : "", i, pad_type_name(pad_devs[i].type));
		}
		if (!len)
			snprintf(det, sizeof(det), "none");
		ui_text(PAGE_X + 150, y, "Detected:", UI_FAINT, 0);
		ui_text_fit(PAGE_X + 240, y, PAGE_W - 264, det, UI_TEXT, 0);
	}
	y += 24;
	for (i = 0; i < PAD_DEVS; i++) {
		char who[24], pl[24];
		if (!pad_devs[i].type)
			continue;
		if (i == 0)
			snprintf(who, sizeof(who), "GamePad");
		else
			snprintf(who, sizeof(who), "Wii Remote %d", i);
		if (pad_devs[i].player >= 0)
			snprintf(pl, sizeof(pl), "player %d", pad_devs[i].player + 1);
		else
			snprintf(pl, sizeof(pl), pad_devs[i].type == PAD_OTHER ? "not used" : "menus only");
		ui_text(PAGE_X + 48, y, who, UI_TEXT, 0);
		ui_text(PAGE_X + 200, y, pad_type_name(pad_devs[i].type), UI_TEXT, 0);
		ui_text(PAGE_X + 470, y, pl, pad_devs[i].player >= 0 ? UI_WARN : UI_FAINT, 0);
		y += 22;
	}
	ui_show();
}

static void page_controls(void)
{
	pad_dev shown[PAD_DEVS];
	int dirty = 0, i, redraw = 1;
	memset(shown, 0, sizeof(shown));
	blog("launcher: controls page");
	ui_input_reset(input_ui());
	for (;;) {
		uint32_t k;
		if (!player_running()) {
			app_quit = 1;
			break;
		}
		k = ui_input(input_ui());
		if (k & (UI_B_B | UI_B_HOME))
			break;
		if (k & (UI_B_LEFT | UI_B_RIGHT | UI_B_A)) {
			pads_padmap = !pads_padmap;
			dirty = redraw = 1;
			input_read();	/* the new assignment, for the list below */
		}
		for (i = 0; i < PAD_DEVS; i++)	/* a controller came or went */
			if (shown[i].type != pad_devs[i].type || shown[i].player != pad_devs[i].player || shown[i].ext != pad_devs[i].ext)
				redraw = 1;
		if (redraw) {
			memcpy(shown, pad_devs, sizeof(shown));
			controls_draw();
			redraw = 0;
		}
		OSSleepTicks(OSMillisecondsToTicks(16));
	}
	if (dirty)
		file_put(HOME_DIR "/settings.txt", "padmap", pads_padmap ? "separate" : "shared");
}

/* ---- launcher ---- */
static int find_autostart(const char *a)
{
	int i, n = atoi(a);
	if (!a[0])
		return -1;
	if (n > 0 && n <= n_games && strspn(a, "0123456789") == strlen(a))
		return n - 1;
	for (i = 0; i < n_games; i++)
		if (strstr(names[i], a))
			return i;
	blog("autostart: no game for \"%s\"", a);
	return -1;
}

int menu_launcher(const char *autostart, const char *message)
{
	static ui_item items[MAX_GAMES];
	static char last[300];
	ui_menu m;
	char sub[200], bios[40];
	FILE *f;
	int i, chosen = -1;

	games_scan();
	app_quit = 0;
	ui_set_backdrop(NULL, 0, 0, 0, 0);
	if (!bios_find(bios, sizeof(bios)) || !n_games) {
		if (!help_page()) {
			ui_clear(0x000000ffu);
			ui_show();
			return -1;
		}
		bios_find(bios, sizeof(bios));
	}
	blog("launcher: %d games, bios %s", n_games, bios);
	if ((i = find_autostart(autostart)) >= 0) {
		blog("launcher: autostart %s", names[i]);
		chosen = i;
	} else {
		memset(&m, 0, sizeof(m));
		m.title = "Kronos";
		m.title_note = PLAYER_RELEASE " " PLAYER_COMMIT;
		m.items = items;
		m.footer = "A: play   X: settings for this game   Y: controls   HOME: quit";
		if (!last[0] && (f = fopen(HOME_DIR "/last.txt", "r"))) {
			if (fgets(last, sizeof(last), f))
				last[strcspn(last, "\r\n")] = 0;
			fclose(f);
		}
		for (i = 0; i < n_games; i++) {
			memset(&items[i], 0, sizeof(items[i]));
			items[i].label = names[i];
			items[i].kind = UI_ITEM_ACTION;
			items[i].help = strrchr(games[i], '/') ? strrchr(games[i], '/') + 1 : games[i];
			if (!strcmp(games[i], last))
				m.sel = i;
		}
		m.n = n_games;
		if (message && message[0])
			snprintf(sub, sizeof(sub), "%s", message);
		else
			snprintf(sub, sizeof(sub), "%d game%s   Kronos Wii U %s%s%s", n_games, n_games == 1 ? "" : "s", PLAYER_RELEASE,
			 PLAYER_BUILD[0] ? " " : "", PLAYER_BUILD);
		m.subtitle = sub;
		ui_input_reset(input_ui());
		blog("launcher: game list shown (%d games)", n_games);
		while (chosen < 0) {
			uint32_t k;
			ui_draw_menu(&m, 0);
			ui_show();
			k = menu_wait(&m, 0, 1);
			if (app_quit || (k & UI_B_HOME))
				break;
			if (k & UI_B_X)
				page_game_settings(m.sel);
			else if (k & UI_B_Y)
				page_controls();
			else if (k & UI_B_A)
				chosen = m.sel;
			if (app_quit)
				break;
			if (k & (UI_B_X | UI_B_Y))
				ui_input_reset(input_ui());
		}
	}
	if (chosen >= 0) {
		snprintf(last, sizeof(last), "%s", games[chosen]);
		if ((f = fopen(HOME_DIR "/last.txt", "w"))) {
			fprintf(f, "%s\n", games[chosen]);
			fclose(f);
		}
		blog("launcher: chose %s", names[chosen]);	/* play() puts up the loading screen (load_screen.c) */
	} else {
		blog("launcher: quit (%s)", app_quit ? "system" : "HOME");
		ui_clear(0x000000ffu);
		ui_show();
	}
	return chosen;
}

/* ---- pause menu ---- */
#if KR_RELEASE	/* the release build has no scene recorder */
enum { IG_RESUME, IG_SAVE, IG_LOAD, IG_SLOT, IG_RESET, IG_LIST, IG_QUIT, IG_N };
#else
enum { IG_RESUME, IG_SAVE, IG_LOAD, IG_SLOT, IG_REC, IG_RESET, IG_LIST, IG_QUIT, IG_N };
#endif

int menu_ingame(const char *title)
{
	static int slot = 1;
	ui_item items[IG_N];
	ui_menu m;
	char msg[80];
#if !KR_RELEASE
	char rec_label[64];
#endif
	int armed = -1, ret = MENU_RESUME;
	snprintf(msg, sizeof(msg), "Paused   timing: %s", player_timing_now());
#if !KR_RELEASE
	if (scene_recording())
		snprintf(msg, sizeof(msg), "Paused, recording %s   timing: %s", scene_name(), player_timing_now());
#endif
	memset(&m, 0, sizeof(m));
	m.title = title;
	m.subtitle = msg;
	m.items = items;
	m.n = IG_N;
	m.footer = "A: select   Left/Right: slot   B or HOME: resume";
	player_ui_backdrop(1);
	ui_input_reset(input_ui());
	blog("menu: open");
	for (;;) {
		uint32_t k;
		memset(items, 0, sizeof(items));
		items[IG_RESUME].label = "Resume";
		items[IG_RESUME].help = "";
		items[IG_SAVE].label = "Save state";
		items[IG_SAVE].help = "Saves to the slot below (also in game: hold - and press L, slot 1).";
		items[IG_LOAD].label = "Load state";
		items[IG_LOAD].disabled = !state_slot_used(slot);
		items[IG_LOAD].help = "Loads the slot below (also in game: hold - and press R, slot 1).";
		items[IG_SLOT].label = "State slot";
		items[IG_SLOT].kind = UI_ITEM_CHOICE;
		items[IG_SLOT].help = "";
		snprintf(items[IG_SLOT].value, sizeof(items[IG_SLOT].value), "%d%s", slot, state_slot_used(slot) ? "" : " (empty)");
#if !KR_RELEASE
		if (scene_recording()) {
			snprintf(rec_label, sizeof(rec_label), "Stop recording (%u s)", (scene_frames() + 30) / 60);
			items[IG_REC].label = rec_label;
			items[IG_REC].help = "Writes the scene (its state and the buttons pressed) to sd:/wiiu/kronos/scenes.";
		} else {
			items[IG_REC].label = "Record scene";
			items[IG_REC].help = "Saves a state here and records the buttons from Resume on, for a benchmark scene. "
					     "Stop it here (or hold - and press ZL for both).";
		}
#endif
		items[IG_RESET].label = "Reset game";
		items[IG_RESET].help = "Restarts the game, as the Saturn's reset button.";
		items[IG_LIST].label = armed == IG_LIST ? "Back to the game list: press A again" : "Back to the game list";
		items[IG_LIST].help = "Closes this game (Kronos restarts to show the list). The game's own saves are kept; "
				      "save a state first to come back to this exact spot.";
		items[IG_QUIT].label = armed == IG_QUIT ? "Quit: press A again" : "Quit to the Wii U Menu";
		items[IG_QUIT].help = "The game's own saves are kept; save a state first to come back to this exact spot.";
		ui_draw_menu(&m, 1);
		ui_show();
		k = menu_wait(&m, 1, 0);
		if (app_quit) {
			ret = MENU_QUIT;
			break;
		}
		if (k & (UI_B_B | UI_B_HOME))
			break;
		if (m.sel != armed)
			armed = -1;
		if (m.sel == IG_SLOT && (k & (UI_B_LEFT | UI_B_RIGHT | UI_B_A)))
			slot = (k & UI_B_LEFT) ? (slot + 2) % 4 + 1 : slot % 4 + 1;
		if (!(k & UI_B_A))
			continue;
		if (m.sel == IG_RESUME)
			break;
		if (m.sel == IG_SAVE)
			snprintf(msg, sizeof(msg), state_save_slot(slot) ? "Saved to slot %d" : "Saving to slot %d FAILED", slot);
		if (m.sel == IG_LOAD) {
			if (state_load_slot(slot))
				break;
			snprintf(msg, sizeof(msg), "Loading slot %d FAILED", slot);
		}
#if !KR_RELEASE
		if (m.sel == IG_REC) {
			if (scene_recording())
				snprintf(msg, sizeof(msg), scene_rec_stop("pause menu") ? "Scene %s saved" : "Scene %s: write FAILED",
					 scene_name());
			else if (scene_rec_start())
				break;	/* back to the game: the recording starts with the next frame */
			else
				snprintf(msg, sizeof(msg), "Record scene FAILED");
		}
#endif
		if (m.sel == IG_RESET) {
			player_reset_game();
			break;
		}
		if (m.sel == IG_LIST || m.sel == IG_QUIT) {
			if (armed == m.sel) {
				ret = m.sel == IG_LIST ? MENU_TO_LIST : MENU_QUIT;
				break;
			}
			armed = m.sel;
		}
	}
	player_ui_backdrop(0);
	if (ret == MENU_RESUME)
		ui_hide();
	else {
		ui_clear(0x000000ffu);	/* black while the game closes */
		ui_show();
	}
	ui_input_reset(input_ui());
	blog("menu: %s", ret == MENU_RESUME ? "resume" : ret == MENU_TO_LIST ? "back to the game list" : "quit");
	return ret;
}
