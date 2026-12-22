/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Kronos player: the splash at start, see splash.h. The layout follows the Wii U Menu splash (wiiu/art/make_art.py):
 * the logo on its own white, the text centred under it, the warning in the same muted orange. */
#include <stdio.h>
#include <string.h>
#include "player_int.h"
#include "splash.h"
#include "ui/ui.h"
#include "ui/kronos_logo.h"

#define WHITE	0xffffffffu
#define BLUE	0x005aa0ffu	/* the logo's K */
#define GREY	0x46465affu
#define ORANGE	0xc47030ffu	/* make_art.py ORANGE */
#define HINT	0x8a8a9affu
#define LOGO_Y	12
#define TEXT_Y	(LOGO_Y + KRONOS_LOGO_SIZE + 8)

/* the layout and wording of Azahar's splash; the credit names the original authors (README-WiiU.md Credits) */
#define CREDIT	"Credits: Kronos team (FCare) and all Yabause developers"
#define WARNING	"Experimental build. Not ready for release."

static void centred(int y, const char *s, uint32_t rgba, int big)
{
	ui_text((UI_W - ui_text_width(s, big)) / 2, y, s, rgba, big);
}

void splash_version(char *out, size_t n, const char *core_version, const char *release, const char *commit)
{
	const char *v = core_version && core_version[0] ? core_version : "?";
	int len;
	if (*v == 'v')
		v++;
	len = (int)strcspn(v, " ");
	snprintf(out, n, "Version %.*s  %s  (%s)", len, v, release, commit);
}

void splash_draw(const char *version_line)
{
	int y = TEXT_Y;
	ui_clear(WHITE);
	ui_image((UI_W - KRONOS_LOGO_SIZE) / 2, LOGO_Y, KRONOS_LOGO_SIZE, KRONOS_LOGO_SIZE, kronos_logo_rgba);
	centred(y, "Kronos Sega Saturn Emulator for Wii U", BLUE, 1);
	y += ui_line_h(1) + 4;
	centred(y, version_line, GREY, 0);
	y += ui_line_h(0);
	centred(y, "Wii U build: perfcrash using Claude", GREY, 0);
	y += ui_line_h(0);
	centred(y, CREDIT, GREY, 0);
	y += ui_line_h(0) + 16;
	centred(y, WARNING, ORANGE, 0);
	centred(UI_H - 40, "A: continue", HINT, 0);
}

void splash_show(const char *core_version)
{
	char line[120];
	splash_version(line, sizeof(line), core_version, PLAYER_RELEASE, PLAYER_COMMIT);
	blog("splash: %s", line);
	splash_draw(line);
	ui_show();
	menu_hold(SPLASH_MS);
}
