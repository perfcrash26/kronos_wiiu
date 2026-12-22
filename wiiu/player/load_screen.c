/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Kronos player: the loading screen and the disc check, see load_screen.h. */
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "player_int.h"
#include "load_screen.h"
#include "ui/ui.h"

/* the page's text column (ui_draw_page's panel: 40, 24, UI_W - 80 wide) */
#define COL_X	64
#define COL_W	(UI_W - 2 * COL_X)
#define FILE_Y	74
#define BODY_Y	130
#define STAGE_H	34

static char game[128], file[128];
static const char *const stage_label[LOAD_STAGES] = { "reading the disc", "starting the Saturn", "first frame" };
/* each reason: what happened, and what to do (or NULL) */
static const char *const why_text[LOAD_WHY_N][2] = {
	[LOAD_OK] = { "", NULL },
	[LOAD_NO_BIOS] = { "The Saturn BIOS is missing.",
			   "Put mpr-17933.bin or saturn_bios.bin in " HOME_DIR_SHOWN "/system/." },
	[LOAD_NO_DISC] = { "The game's file (above) could not be opened.", NULL },
	[LOAD_NO_TRACK] = { "A track file named in the .cue is missing:", "It has to be next to the .cue." },
	[LOAD_CORE] = { "The emulator could not load the game.", NULL },
};

static int file_opens(const char *p)
{
	FILE *f = fopen(p, "rb");
	if (!f)
		return 0;
	fclose(f);
	return 1;
}

/* the file name of a "FILE <name> <type>" line (quoted or not), cut in place; NULL for other lines */
static char *cue_file_name(char *line)
{
	char *s = line, *e;
	while (*s == ' ' || *s == '\t')
		s++;
	if (strncasecmp(s, "FILE", 4) || (s[4] != ' ' && s[4] != '\t'))
		return NULL;
	for (s += 4; *s == ' ' || *s == '\t'; s++)
		;
	if (*s == '"')
		e = strchr(++s, '"');
	else
		e = s + strcspn(s, " \t\r\n");
	if (!e || e == s)
		return NULL;
	*e = 0;
	return s;
}

/* as the core opens a track (yabause utils/src/cdbase.c OpenFile): the name as written, else its last part in the
 * .cue's folder */
static int track_found(const char *cue, const char *name)
{
	char p[700];
	const char *base = name, *s;
	int dir;
	if (file_opens(name))
		return 1;
	for (s = name; *s; s++)
		if (*s == '/' || *s == '\\')
			base = s + 1;
	dir = strrchr(cue, '/') ? (int)(strrchr(cue, '/') - cue) + 1 : 0;
	snprintf(p, sizeof(p), "%.*s%s", dir, cue, base);
	return file_opens(p);
}

int load_disc_check(const char *path, char *missing, size_t n)
{
	char line[512], *name;
	const char *dot = strrchr(path, '.');
	int why = LOAD_OK;
	FILE *f = fopen(path, "rb");
	if (!f)
		return LOAD_NO_DISC;
	if (dot && !strcasecmp(dot, ".cue"))
		while (why == LOAD_OK && fgets(line, sizeof(line), f))
			if ((name = cue_file_name(line)) && !track_found(path, name)) {
				snprintf(missing, n, "%s", name);
				why = LOAD_NO_TRACK;
			}
	fclose(f);
	return why;
}

void load_screen_game(const char *name, const char *path)
{
	const char *slash = strrchr(path, '/');
	snprintf(game, sizeof(game), "%s", name);
	snprintf(file, sizeof(file), "%s", slash ? slash + 1 : path);
}

static void header(const char *footer)
{
	ui_draw_page(game, footer);
	ui_text_fit(COL_X, FILE_Y, COL_W, file, UI_FAINT, 0);
}

void load_screen_draw(int stage)
{
	int i;
	header(NULL);
	for (i = 0; i < LOAD_STAGES; i++) {
		char s[64];
		const int y = BODY_Y + i * STAGE_H;
		if (i < stage)
			snprintf(s, sizeof(s), "+  %s", stage_label[i]);
		else if (i == stage)
			snprintf(s, sizeof(s), ">  %s...", stage_label[i]);
		else
			snprintf(s, sizeof(s), "    %s", stage_label[i]);
		ui_text(COL_X, y, s, i == stage ? UI_ACCENT : i < stage ? UI_TEXT : UI_FAINT, 0);
	}
}

void load_screen_draw_failed(int why, const char *detail)
{
	int y = BODY_Y;
	if (why <= LOAD_OK || why >= LOAD_WHY_N)
		why = LOAD_CORE;
	header("A: back to the game list");
	ui_text(COL_X, y, "Could not start the game.", UI_WARN, 1);
	y += ui_line_h(1) + 8;
	ui_text_fit(COL_X, y, COL_W, why_text[why][0], UI_TEXT, 0);
	y += ui_line_h(0);
	if (detail && detail[0]) {
		ui_text_fit(COL_X + 24, y, COL_W - 24, detail, UI_ACCENT, 0);
		y += ui_line_h(0);
	}
	if (why_text[why][1])
		ui_text_fit(COL_X, y + 8, COL_W, why_text[why][1], UI_FAINT, 0);
}

void load_screen_stage(int stage)
{
	blog("loading: %s", stage >= 0 && stage < LOAD_STAGES ? stage_label[stage] : "?");
	load_screen_draw(stage);
	ui_show();
}

void load_screen_failed(int why, const char *detail, int hold_ms)
{
	blog("loading: failed (%d) %s", why, detail ? detail : "");
	load_screen_draw_failed(why, detail);
	ui_show();
	menu_hold(hold_ms);
}
