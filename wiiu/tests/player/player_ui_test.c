/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* x86 test of the player's own screens (README.md here): the splash (splash.c), each loading stage and every failure
 * page (load_screen.c) drawn by the real ui/ui.c into its canvas, written as <out>/<screen>.ppm for compare.py;
 * every text line on the canvas and not cut, but where a test name is too long on purpose; the version line; the
 * disc check on files made here. One "PLAYERUI ..." line a check, then a summary; exit status = failed checks. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "splash.h"
#include "load_screen.h"
#include "ui/ui.h"

static uint32_t shot[UI_W * UI_H];
static int shown, checks, fails;
static const char *out_dir;

/* the frontend's side of ui.h, and player_menu.c's wait */
void ui_present(const uint32_t *rgba)
{
	if (rgba) {
		memcpy(shot, rgba, sizeof(shot));
		shown = 1;
	}
}
void menu_hold(int ms) { (void)ms; }

static void check(int ok, const char *what, const char *detail)
{
	checks++;
	fails += !ok;
	printf("PLAYERUI %s %s%s%s\n", ok ? "ok  " : "FAIL", what, detail ? " " : "", detail ? detail : "");
}

/* the shown canvas as <out>/<name>.ppm; texts all on the canvas, cut only when may_cut */
static void screen(const char *name, int may_cut)
{
	char p[400], d[80];
	FILE *f;
	int i;
	snprintf(p, sizeof(p), "%s/%s.ppm", out_dir, name);
	f = fopen(p, "wb");
	if (f) {
		fprintf(f, "P6\n%d %d\n255\n", UI_W, UI_H);
		for (i = 0; i < UI_W * UI_H; i++) {
			unsigned char px[3] = { shot[i] >> 24, shot[i] >> 16, shot[i] >> 8 };
			fwrite(px, 1, 3, f);
		}
		fclose(f);
	}
	snprintf(d, sizeof(d), "(off the canvas %d, cut %d)", ui_text_off, ui_text_cut);
	snprintf(p, sizeof(p), "screen %s shown and written", name);
	check(shown && f != NULL, p, NULL);
	snprintf(p, sizeof(p), "screen %s texts fit", name);
	check(ui_text_off == 0 && (may_cut ? ui_text_cut > 0 : ui_text_cut == 0), p, d);
	shown = 0;
}

static void screens(void)
{
	char v[120];
	int s, w;
	splash_version(v, sizeof(v), "v2.7.0 e21fe2f98", "Exp2", "0123abcde");
	check(!strcmp(v, "Version 2.7.0  Exp2  (0123abcde)"), "version line", v);
	splash_draw(v);
	ui_show();
	screen("splash", 0);
	splash_version(v, sizeof(v), "v2.7.0", "Exp2 diag", "0123abcde-dirty");
	check(!strcmp(v, "Version 2.7.0  Exp2 diag  (0123abcde-dirty)"), "version line diag", v);
	splash_draw(v);
	ui_show();
	screen("splash_diag", 0);
	load_screen_game("Marvel Super Heroes vs. Street Fighter (Japan) (3M)",
			 "fs:/vol/external01/wiiu/kronos/games/MSHvSF/Marvel Super Heroes vs. Street Fighter (Japan) (3M).cue");
	for (s = 0; s < LOAD_STAGES; s++) {
		char n[16];
		snprintf(n, sizeof(n), "stage%d", s);
		load_screen_stage(s);
		screen(n, 0);
	}
	for (w = LOAD_NO_BIOS; w < LOAD_WHY_N; w++) {
		char n[16];
		snprintf(n, sizeof(n), "failed%d", w);
		load_screen_failed(w, w == LOAD_NO_TRACK ? "Marvel Super Heroes vs. Street Fighter (Japan) (3M) (Track 2).bin"
						  : NULL, 0);
		screen(n, 0);
	}
	load_screen_game("A game whose name is much too long for one line of the loading screen, so it is cut with dots",
			 "/games/A game whose name is much too long for one line of the loading screen, so it is cut with dots, and more.chd");
	load_screen_stage(LOAD_STARTING);
	screen("stage_long", 1);
}

static void put(const char *dir, const char *name, const char *text)
{
	char p[400];
	FILE *f;
	snprintf(p, sizeof(p), "%s/%s", dir, name);
	if ((f = fopen(p, "w"))) {
		fputs(text, f);
		fclose(f);
	}
}

static void disc(const char *dir, const char *name, int want, const char *want_missing)
{
	char p[400], missing[128] = "", what[200];
	int got;
	snprintf(p, sizeof(p), "%s/%s", dir, name);
	got = load_disc_check(p, missing, sizeof(missing));
	snprintf(what, sizeof(what), "disc %s: %d (want %d)", name, got, want);
	check(got == want && (!want_missing || !strcmp(missing, want_missing)), what, missing[0] ? missing : NULL);
}

static void discs(void)
{
	char dir[] = "/tmp/playeruiXXXXXX";
	if (!mkdtemp(dir)) {
		check(0, "disc: temp folder", NULL);
		return;
	}
	put(dir, "Track 01.bin", "x");
	put(dir, "t2.bin", "x");
	put(dir, "game.chd", "x");
	put(dir, "good.cue", "FILE \"Track 01.bin\" BINARY\r\n  TRACK 01 MODE1/2352\r\nfile t2.bin BINARY\r\n");
	put(dir, "pathed.cue", "FILE \"C:\\rips\\Track 01.bin\" BINARY\nFILE \"other/t2.bin\" BINARY\n");
	put(dir, "short.cue", "FILE \"Track 01.bin\" BINARY\nFILE \"Track 02.bin\" BINARY\n");
	disc(dir, "good.cue", LOAD_OK, NULL);
	disc(dir, "pathed.cue", LOAD_OK, NULL);
	disc(dir, "short.cue", LOAD_NO_TRACK, "Track 02.bin");
	disc(dir, "game.chd", LOAD_OK, NULL);
	disc(dir, "gone.chd", LOAD_NO_DISC, NULL);
	disc(dir, "gone.cue", LOAD_NO_DISC, NULL);
}

int main(int argc, char **argv)
{
	out_dir = argc > 1 ? argv[1] : ".";
	screens();
	discs();
	printf("PLAYERUI checks=%d failed=%d\n", checks, fails);
	return fails;
}
