/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* Wii U frontends (player and bench): controllers and the two Saturn pads.
 * (structure and the test script idea from our pcsx_rearmed Wii U port, frontend/wiiu_player/player.c)
 *
 * Controllers: the GamePad (VPAD) and, on Wii Remote channels 1-4 (KPAD), a Wii U Pro Controller or a Classic
 * Controller / Classic Controller Pro. Each type has its own button bits and its own table to the common PB_*
 * buttons (named as printed on the controllers); one table (pad_map) then gives the Saturn pad:
 *
 *   Saturn   D-pad                  A  B  C    X  Y  Z    L   R   Start
 *   Wii U    D-pad or left stick    Y  B  A    L  X  R    ZL  ZR  +
 *
 * The bottom arc Y-B-A is Saturn A-B-C; Saturn Y is above B as on the Saturn pad, X and Z are on the shoulders.
 * - (Minus) is the shortcut key: while it is held, that controller sends nothing to the game. HOME opens the menu.
 *
 * Players (Saturn ports 1 and 2, each a standard digital pad). "Controller 1 / 2" are the first and second
 * connected Pro or Classic Controllers in channel order:
 *   padmap=shared (default):  GamePad and controller 1 are player 1, controller 2 is player 2
 *   padmap=separate:          GamePad is player 1, controller 1 is player 2
 * Further controllers work the menus only.
 *
 * Test script (config.txt test_input=<file>), one tick per input_read (60 per second in the menus, one per frame
 * in a game):
 *   <tick> <ticks held> <who> <button>[+<button>...]
 *       who: gamepad, pro1-pro4, classic1-classic4 (the number is the Wii Remote channel)
 *       buttons: a b x y up down left right l r zl zr plus minus home, sup sdown sleft sright (left stick),
 *                none (the controller is only connected)
 *   <tick> shot <name>     logs "SHOT <name>" and holds still for 2.5 s: the test driver grabs the screen
 * A scripted controller is connected for the whole run. Its buttons are put into a VPADStatus / KPADStatus (the
 * device's own bits, extension type and stick), which then takes the same path as a real controller's. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <padscore/kpad.h>
#include <padscore/wpad.h>
#include <vpad/input.h>
#include "log_wiiu.h"
#include "pads_wiiu.h"

int pads_padmap;
pad_dev pad_devs[PAD_DEVS];
static uint32_t swallow[PAD_DEVS];	/* buttons held when a menu closed: not for the game until released */
uint32_t input_all, input_saturn[SAT_PORTS], input_tick;
int input_quit_hold, input_log;
unsigned input_shots;

const pad_mapping pad_map[] = {
	{ "Up", "D-pad / left stick", PB_UP, SAT_UP }, { "Down", "D-pad / left stick", PB_DOWN, SAT_DOWN },
	{ "Left", "D-pad / left stick", PB_LEFT, SAT_LEFT }, { "Right", "D-pad / left stick", PB_RIGHT, SAT_RIGHT },
	{ "A", "Y", PB_Y, SAT_A }, { "B", "B", PB_B, SAT_B }, { "C", "A", PB_A, SAT_C },
	{ "X", "L", PB_L, SAT_X }, { "Y", "X", PB_X, SAT_Y }, { "Z", "R", PB_R, SAT_Z },
	{ "L", "ZL", PB_ZL, SAT_L }, { "R", "ZR", PB_ZR, SAT_R }, { "Start", "+", PB_PLUS, SAT_START },
};
const int pad_map_n = sizeof(pad_map) / sizeof(pad_map[0]);

/* each device's own bits -> PB_* */
struct bmap { uint32_t dev, pb; };
static const struct bmap vpad_map[] = {
	{ VPAD_BUTTON_A, PB_A }, { VPAD_BUTTON_B, PB_B }, { VPAD_BUTTON_X, PB_X }, { VPAD_BUTTON_Y, PB_Y },
	{ VPAD_BUTTON_UP, PB_UP }, { VPAD_BUTTON_DOWN, PB_DOWN }, { VPAD_BUTTON_LEFT, PB_LEFT },
	{ VPAD_BUTTON_RIGHT, PB_RIGHT }, { VPAD_BUTTON_L, PB_L }, { VPAD_BUTTON_R, PB_R }, { VPAD_BUTTON_ZL, PB_ZL },
	{ VPAD_BUTTON_ZR, PB_ZR }, { VPAD_BUTTON_PLUS, PB_PLUS }, { VPAD_BUTTON_MINUS, PB_MINUS },
	{ VPAD_BUTTON_HOME, PB_HOME }, { 0, 0 },
};
static const struct bmap pro_map[] = {
	{ WPAD_PRO_BUTTON_A, PB_A }, { WPAD_PRO_BUTTON_B, PB_B }, { WPAD_PRO_BUTTON_X, PB_X }, { WPAD_PRO_BUTTON_Y, PB_Y },
	{ WPAD_PRO_BUTTON_UP, PB_UP }, { WPAD_PRO_BUTTON_DOWN, PB_DOWN }, { WPAD_PRO_BUTTON_LEFT, PB_LEFT },
	{ WPAD_PRO_BUTTON_RIGHT, PB_RIGHT }, { WPAD_PRO_BUTTON_L, PB_L }, { WPAD_PRO_BUTTON_R, PB_R },
	{ WPAD_PRO_TRIGGER_ZL, PB_ZL }, { WPAD_PRO_TRIGGER_ZR, PB_ZR }, { WPAD_PRO_BUTTON_PLUS, PB_PLUS },
	{ WPAD_PRO_BUTTON_MINUS, PB_MINUS }, { WPAD_PRO_BUTTON_HOME, PB_HOME }, { 0, 0 },
};
/* Classic Controller and Classic Controller Pro: the Classic's L and R are its (clicking) shoulder buttons */
static const struct bmap classic_map[] = {
	{ WPAD_CLASSIC_BUTTON_A, PB_A }, { WPAD_CLASSIC_BUTTON_B, PB_B }, { WPAD_CLASSIC_BUTTON_X, PB_X },
	{ WPAD_CLASSIC_BUTTON_Y, PB_Y }, { WPAD_CLASSIC_BUTTON_UP, PB_UP }, { WPAD_CLASSIC_BUTTON_DOWN, PB_DOWN },
	{ WPAD_CLASSIC_BUTTON_LEFT, PB_LEFT }, { WPAD_CLASSIC_BUTTON_RIGHT, PB_RIGHT }, { WPAD_CLASSIC_BUTTON_L, PB_L },
	{ WPAD_CLASSIC_BUTTON_R, PB_R }, { WPAD_CLASSIC_BUTTON_ZL, PB_ZL }, { WPAD_CLASSIC_BUTTON_ZR, PB_ZR },
	{ WPAD_CLASSIC_BUTTON_PLUS, PB_PLUS }, { WPAD_CLASSIC_BUTTON_MINUS, PB_MINUS },
	{ WPAD_CLASSIC_BUTTON_HOME, PB_HOME }, { 0, 0 },
};

static const struct { const char *name; uint32_t pb; } pb_names[] = {
	{ "a", PB_A }, { "b", PB_B }, { "x", PB_X }, { "y", PB_Y }, { "up", PB_UP }, { "down", PB_DOWN },
	{ "left", PB_LEFT }, { "right", PB_RIGHT }, { "l", PB_L }, { "r", PB_R }, { "zl", PB_ZL }, { "zr", PB_ZR },
	{ "plus", PB_PLUS }, { "minus", PB_MINUS }, { "home", PB_HOME },
};
#define N_PB (sizeof(pb_names) / sizeof(pb_names[0]))

const char *pad_type_name(int type)
{
	return type == PAD_GAMEPAD ? "GamePad" : type == PAD_PRO ? "Pro Controller" :
	       type == PAD_CLASSIC ? "Classic Controller" : type == PAD_OTHER ? "Wii Remote (not a pad)" : "none";
}

void sat_names(uint32_t sat, char *out, size_t n)
{
	static const char *const nm[] = { "UP", "DOWN", "LEFT", "RIGHT", "A", "B", "C", "X", "Y", "Z", "L", "R", "START" };
	size_t len = 0;
	unsigned i;
	out[0] = 0;
	for (i = 0; i < sizeof(nm) / sizeof(nm[0]); i++)
		if (sat & (1u << i))
			len += snprintf(out + len, len < n ? n - len : 0, "%s%s", len ? " " : "", nm[i]);
	if (!len)
		snprintf(out, n, "-");
}

static void pb_text(uint32_t pb, uint32_t stick, char *out, size_t n)
{
	size_t len = 0;
	unsigned i;
	out[0] = 0;
	for (i = 0; i < N_PB; i++)
		if (pb & pb_names[i].pb)
			len += snprintf(out + len, len < n ? n - len : 0, "%s%s%s", len ? "+" : "",
					stick & pb_names[i].pb ? "s-" : "", pb_names[i].name);
	if (!len)
		snprintf(out, n, "-");
}

static uint32_t to_pb(const struct bmap *m, uint32_t dev)
{
	uint32_t pb = 0;
	for (; m->dev; m++)
		if (dev & m->dev)
			pb |= m->pb;
	return pb;
}

static uint32_t from_pb(const struct bmap *m, uint32_t pb)
{
	uint32_t dev = 0;
	for (; m->dev; m++)
		if (pb & m->pb)
			dev |= m->dev;
	return dev;
}

static uint32_t stick_pb(float x, float y)
{
	return (x < -0.5f ? PB_LEFT : 0) | (x > 0.5f ? PB_RIGHT : 0) | (y > 0.5f ? PB_UP : 0) | (y < -0.5f ? PB_DOWN : 0);
}

/* ---- test script ---- */
#define SCRIPT_MAX 400
static struct {
	uint32_t tick, len, pb;
	int dev;		/* pad_devs index */
	float sx, sy;		/* left stick */
	char shot[40];
} script[SCRIPT_MAX];
static int n_script;
static int script_type[PAD_DEVS];	/* PAD_* of the scripted controller on this device slot, 0: not scripted */

void input_load_script(const char *path)
{
	char line[200];
	FILE *f = fopen(path, "r");
	if (!f) {
		blog("test_input: can't open %s", path);
		return;
	}
	while (fgets(line, sizeof(line), f) && n_script < SCRIPT_MAX) {
		unsigned t, len;
		char who[40], btn[120], *tok, *save;
		int dev, type;
		unsigned i;
		if (line[0] == '#' || sscanf(line, "%u %39s", &t, who) != 2)
			continue;
		memset(&script[n_script], 0, sizeof(script[0]));
		script[n_script].tick = t;
		if (!strcmp(who, "shot")) {
			if (sscanf(line, "%*u %*s %39s", script[n_script].shot) == 1)
				n_script++;
			continue;
		}
		if (sscanf(line, "%u %u %39s %119s", &t, &len, who, btn) != 4) {
			blog("test_input: bad line: %s", line);
			continue;
		}
		if (!strcmp(who, "gamepad")) {
			dev = 0;
			type = PAD_GAMEPAD;
		} else if (!strncmp(who, "pro", 3) && who[3] >= '1' && who[3] <= '4' && !who[4]) {
			dev = who[3] - '0';
			type = PAD_PRO;
		} else if (!strncmp(who, "classic", 7) && who[7] >= '1' && who[7] <= '4' && !who[8]) {
			dev = who[7] - '0';
			type = PAD_CLASSIC;
		} else {
			blog("test_input: unknown controller %s", who);
			continue;
		}
		if (script_type[dev] && script_type[dev] != type) {
			blog("test_input: %s ignored, that channel is scripted as a %s", who, pad_type_name(script_type[dev]));
			continue;
		}
		script_type[dev] = type;
		script[n_script].len = len;
		script[n_script].dev = dev;
		for (tok = strtok_r(btn, "+", &save); tok; tok = strtok_r(NULL, "+", &save)) {
			for (i = 0; i < N_PB; i++)
				if (!strcmp(tok, pb_names[i].name))
					script[n_script].pb |= pb_names[i].pb;
			if (!strcmp(tok, "sup")) script[n_script].sy = 1.0f;
			if (!strcmp(tok, "sdown")) script[n_script].sy = -1.0f;
			if (!strcmp(tok, "sleft")) script[n_script].sx = -1.0f;
			if (!strcmp(tok, "sright")) script[n_script].sx = 1.0f;
		}
		n_script++;
	}
	fclose(f);
	blog("test_input: %d lines from %s", n_script, path);
}

/* the scripted buttons and stick of one device slot at tick t */
static uint32_t script_at(int dev, uint32_t t, float *sx, float *sy)
{
	uint32_t pb = 0;
	int i;
	for (i = 0; i < n_script; i++)
		if (!script[i].shot[0] && script[i].dev == dev && t >= script[i].tick && t < script[i].tick + script[i].len) {
			pb |= script[i].pb;
			if (script[i].sx != 0.0f) *sx = script[i].sx;
			if (script[i].sy != 0.0f) *sy = script[i].sy;
		}
	return pb;
}

static void script_shots(uint32_t t)
{
	int i;
	for (i = 0; i < n_script; i++)
		if (script[i].shot[0] && script[i].tick == t) {
			blog("SHOT %s", script[i].shot);
			OSSleepTicks(OSMillisecondsToTicks(2500));	/* hold still while the driver grabs the screen */
			input_shots++;
		}
}

/* ---- reading ---- */
void input_init(void)
{
	VPADInit();
	WPADInit();
	KPADInit();
	WPADEnableURCC(TRUE);		/* Wii U Pro Controllers */
	WPADEnableWiiRemote(TRUE);	/* Wii Remotes, for their Classic Controllers */
}

/* the GamePad into d[0]: its last sample (a read can find none), scripted buttons joined in */
static void read_gamepad(pad_dev *d0)
{
	/* the last sample of each controller stands until a new one comes or it disconnects: a read can find no new
	 * sample, and taking that as "nothing held" would turn a held button into repeated presses */
	static VPADStatus vs;
	static int vs_ok;
	VPADStatus vfresh;
	VPADReadError ve = VPAD_READ_SUCCESS;

	if (VPADRead(VPAD_CHAN_0, &vfresh, 1, &ve) == 1 && ve == VPAD_READ_SUCCESS) {
		vs = vfresh;
		vs_ok = 1;
	} else if (ve != VPAD_READ_NO_SAMPLES)
		vs_ok = 0;
	{
		VPADStatus v;
		int ok = vs_ok;
		if (ok)
			v = vs;
		else
			memset(&v, 0, sizeof(v));
		if (script_type[0]) {	/* scripted buttons join the real GamePad's (or stand in for it) */
			float sx = 0, sy = 0;
			v.hold |= from_pb(vpad_map, script_at(0, input_tick, &sx, &sy));
			if (sx != 0.0f) v.leftStick.x = sx;
			if (sy != 0.0f) v.leftStick.y = sy;
			ok = 1;
		}
		if (ok) {
			d0->type = PAD_GAMEPAD;
			d0->pb = to_pb(vpad_map, v.hold);
			d0->stick = stick_pb(v.leftStick.x, v.leftStick.y) & ~d0->pb;
			d0->pb |= d0->stick;
			d0->player = 0;
		}
	}
}

/* the Wii Remote channels into d[1..4]: Pro and Classic Controllers (or a scripted one), their players */
static void read_wpads(pad_dev *d)
{
	static KPADStatus last_ks[4];
	static int ks_ok[4];
	int ch, rank = 0;

	for (ch = 0; ch < 4; ch++) {
		KPADStatus ks;
		KPADError ke = KPAD_ERROR_OK;
		int ok;
		if (KPADReadEx((KPADChan)ch, &ks, 1, &ke) == 1 && ke == KPAD_ERROR_OK) {
			last_ks[ch] = ks;
			ks_ok[ch] = 1;
		} else if (ke != KPAD_ERROR_NO_SAMPLES)
			ks_ok[ch] = 0;	/* disconnected */
		ok = ks_ok[ch];
		if (ok)
			ks = last_ks[ch];
		if (script_type[ch + 1]) {	/* a scripted controller takes the channel */
			float sx = 0, sy = 0;
			uint32_t pb = script_at(ch + 1, input_tick, &sx, &sy);
			memset(&ks, 0, sizeof(ks));
			if (script_type[ch + 1] == PAD_PRO) {
				ks.extensionType = WPAD_EXT_PRO_CONTROLLER;
				ks.pro.hold = from_pb(pro_map, pb);
				ks.pro.leftStick.x = sx;
				ks.pro.leftStick.y = sy;
			} else {
				ks.extensionType = WPAD_EXT_CLASSIC;
				ks.classic.hold = from_pb(classic_map, pb);
				ks.classic.leftStick.x = sx;
				ks.classic.leftStick.y = sy;
			}
			ok = 1;
		}
		if (!ok)
			continue;
		d[ch + 1].ext = ks.extensionType;
		if (ks.extensionType == WPAD_EXT_PRO_CONTROLLER) {
			d[ch + 1].type = PAD_PRO;
			d[ch + 1].pb = to_pb(pro_map, ks.pro.hold);
			d[ch + 1].stick = stick_pb(ks.pro.leftStick.x, ks.pro.leftStick.y) & ~d[ch + 1].pb;
			d[ch + 1].pb |= d[ch + 1].stick;
		} else if (ks.extensionType == WPAD_EXT_CLASSIC || ks.extensionType == WPAD_EXT_MPLUS_CLASSIC) {
			d[ch + 1].type = PAD_CLASSIC;
			d[ch + 1].pb = to_pb(classic_map, ks.classic.hold);
			d[ch + 1].stick = stick_pb(ks.classic.leftStick.x, ks.classic.leftStick.y) & ~d[ch + 1].pb;
			d[ch + 1].pb |= d[ch + 1].stick;
		} else {
			d[ch + 1].type = PAD_OTHER;
			continue;
		}
		/* the first and second connected controllers, in channel order */
		if (pads_padmap == 0)
			d[ch + 1].player = rank < 2 ? rank : -1;
		else
			d[ch + 1].player = rank == 0 ? 1 : -1;
		rank++;
	}
}

/* input_all and the two Saturn pads from the devices (held buttons swallowed, minus held: nothing to the game) */
static void map_saturn(const pad_dev *d, uint32_t *sat)
{
	int i;
	input_all = 0;
	for (i = 0; i < PAD_DEVS; i++) {
		int k;
		input_all |= d[i].pb;
		swallow[i] &= d[i].pb;
		if (d[i].player < 0 || (d[i].pb & PB_MINUS))	/* - held: shortcuts, nothing to the game */
			continue;
		for (k = 0; k < pad_map_n; k++)
			if (d[i].pb & ~swallow[i] & pad_map[k].pb)
				sat[d[i].player] |= pad_map[k].sat;
	}
	/* a Saturn pad cannot hold opposite directions (two controllers on one player could) */
	for (i = 0; i < SAT_PORTS; i++) {
		if ((sat[i] & (SAT_UP | SAT_DOWN)) == (SAT_UP | SAT_DOWN))
			sat[i] &= ~(SAT_UP | SAT_DOWN);
		if ((sat[i] & (SAT_LEFT | SAT_RIGHT)) == (SAT_LEFT | SAT_RIGHT))
			sat[i] &= ~(SAT_LEFT | SAT_RIGHT);
	}
}

/* log: who is which player whenever that changes, then one line with everything connected */
static void log_devices(const pad_dev *d, const pad_dev *prev, int prev_padmap)
{
	int i, summary = 0;
	for (i = 0; i < PAD_DEVS; i++)
		if (d[i].type != prev[i].type || d[i].player != prev[i].player || d[i].ext != prev[i].ext ||
		    pads_padmap != prev_padmap) {
			char who[24], pl[24];
			if (!d[i].type && !prev[i].type)
				continue;
			summary = 1;
			if (i == 0)
				snprintf(who, sizeof(who), "GamePad");
			else
				snprintf(who, sizeof(who), "channel %d", i);
			if (d[i].player >= 0)
				snprintf(pl, sizeof(pl), "player %d", d[i].player + 1);
			else
				snprintf(pl, sizeof(pl), "menus only");
			if (d[i].type)
				blog("pads: %s: %s -> %s (padmap=%s)", who, pad_type_name(d[i].type),
				     d[i].type == PAD_OTHER ? "not used" : pl, pads_padmap ? "separate" : "shared");
			else
				blog("pads: %s: disconnected", who);
		}
	if (summary) {	/* one line with everything connected: type per channel (and KPAD's extension type), player */
		char line[400];
		int len = 0;
		for (i = 0; i < PAD_DEVS; i++) {
			char pl[24];
			if (d[i].player >= 0)
				snprintf(pl, sizeof(pl), "player %d", d[i].player + 1);
			else
				snprintf(pl, sizeof(pl), d[i].type == PAD_OTHER ? "not used" : "menus only");
			if (i == 0)
				len += snprintf(line + len, sizeof(line) - len, "GamePad=%s", d[0].type ? pl : "none");
			else if (d[i].type)
				len += snprintf(line + len, sizeof(line) - len, "; ch%d=%s (ext 0x%02x) %s", i, pad_type_name(d[i].type),
						(unsigned)d[i].ext & 0xff, pl);
			else
				len += snprintf(line + len, sizeof(line) - len, "; ch%d=none", i);
		}
		blog("pads: connected: %s; padmap=%s", line, pads_padmap ? "separate" : "shared");
	}
}

/* padlog=1: every change of buttons */
static void log_buttons(const pad_dev *d, const pad_dev *prev, const uint32_t *sat, const uint32_t *prev_sat)
{
	int i, changed = 0;
	for (i = 0; i < PAD_DEVS; i++)
		changed |= d[i].pb != prev[i].pb || d[i].stick != prev[i].stick;
	changed |= sat[0] != prev_sat[0] || sat[1] != prev_sat[1];
	if (input_log && changed) {
		char line[400], b[100], s1[80], s2[80];
		int len = 0;
		for (i = 0; i < PAD_DEVS; i++) {
			if (!d[i].pb)
				continue;
			pb_text(d[i].pb, d[i].stick, b, sizeof(b));
			if (i == 0)
				len += snprintf(line + len, sizeof(line) - len, " gamepad=%s", b);
			else
				len += snprintf(line + len, sizeof(line) - len, " %s%d=%s", d[i].type == PAD_PRO ? "pro" : "classic", i, b);
		}
		if (!len)
			snprintf(line, sizeof(line), " (released)");
		sat_names(sat[0], s1, sizeof(s1));
		sat_names(sat[1], s2, sizeof(s2));
		blog("PAD t=%u%s => P1=[%s] P2=[%s]", (unsigned)input_tick, line, s1, s2);
	}
}

void input_read(void)
{
	static pad_dev prev[PAD_DEVS];
	static uint32_t prev_sat[SAT_PORTS];
	static int prev_padmap = -1;
	pad_dev d[PAD_DEVS];
	int i;
	uint32_t sat[SAT_PORTS] = { 0, 0 };

	script_shots(input_tick);
	memset(d, 0, sizeof(d));
	for (i = 0; i < PAD_DEVS; i++)
		d[i].player = -1;
	read_gamepad(&d[0]);
	read_wpads(d);
	map_saturn(d, sat);
	log_devices(d, prev, prev_padmap);
	prev_padmap = pads_padmap;
	log_buttons(d, prev, sat, prev_sat);
	memcpy(prev, d, sizeof(prev));
	memcpy(pad_devs, d, sizeof(pad_devs));
	prev_sat[0] = input_saturn[0] = sat[0];
	prev_sat[1] = input_saturn[1] = sat[1];
	input_tick++;
	if ((input_all & (PB_MINUS | PB_PLUS)) == (PB_MINUS | PB_PLUS))
		input_quit_hold++;
	else
		input_quit_hold = 0;
}

/* a menu closed (or a game starts): what is held now is the menu's, not a press for the game */
void input_swallow_held(void)
{
	int i;
	for (i = 0; i < PAD_DEVS; i++)
		swallow[i] = pad_devs[i].pb;
}
