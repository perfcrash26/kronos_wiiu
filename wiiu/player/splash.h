/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Kronos player: the splash at start (splash.c). The Kronos logo on white, "Kronos Sega Saturn Emulator", the version
 * line, the authors and the experimental-build warning, for SPLASH_MS or until A. player.c decides whether it shows:
 * not after a restart to the game list, not for autostart (tests), only with splash=1 in settings.txt
 * (default off: the Wii U Menu loading picture is the splash).
 * Drawing is plain C on ui/ui.c (tested on x86: wiiu/tests/player); the wait is player_menu.c's menu_hold. */
#ifndef SPLASH_H
#define SPLASH_H
#include <stddef.h>

#define SPLASH_MS 3000

/* "Version <core>  <release>  (<commit>)"; core: the core's library_version ("v2.7.0 <hash>": its first word, without
 * the v) */
void splash_version(char *out, size_t n, const char *core_version, const char *release, const char *commit);
/* the splash on the canvas (not shown) */
void splash_draw(const char *version_line);
/* draws and shows it, then holds it SPLASH_MS or until A */
void splash_show(const char *core_version);
#endif
