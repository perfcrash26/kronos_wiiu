/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* <state>.ext beside a save state: what Kronos states leave out and a run needs to go on from the state as the run
 * that saved it did (the player's recorded scenes, kronos_bench savestate/loadstate): backup RAM, and the core's
 * own extras: YabauseStateExtra (frame count = the SMPC clock, fractional microseconds, VDP1's cycle budget),
 * Vdp1StateExtra (command list progress, draw clock, frame change flags), MSH2/SSH2StateExtra (pending interrupts,
 * the watchdog, sleep, cycle fractions: SH2LoadState resets them), ScspStateExtra (the CD audio ring, which
 * also times the CD block; the sound thread's position in its frame).
 * Layout, host byte order (states are only good for the byte order that wrote them anyway):
 *   "KRSX", u32 version 2, u32 backup RAM bytes, those bytes, then per extra (system, VDP1, sound, master SH-2,
 *   slave SH-2) u32 bytes + those bytes.
 * Header only: kronos_bench and the player include it. Between frames only. */
#ifndef STATE_EXT_H
#define STATE_EXT_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint8_t *BupRam;
extern uint32_t backup_file_size;
extern uint32_t YabauseStateExtra(void *buf, int save);
extern uint32_t Vdp1StateExtra(void *buf, int save);
extern uint32_t ScspStateExtra(void *buf, int save);
extern uint32_t MSH2StateExtra(void *buf, int save);
extern uint32_t SSH2StateExtra(void *buf, int save);

#define STATE_EXT_N 5
static uint32_t (*const state_ext_fn[STATE_EXT_N])(void *, int) = { YabauseStateExtra, Vdp1StateExtra, ScspStateExtra,
								       MSH2StateExtra, SSH2StateExtra };

/* returns 1 when written */
static inline int state_ext_write(const char *path)
{
	uint32_t hdr[2] = { 2, BupRam ? backup_file_size : 0 };
	FILE *f = fopen(path, "wb");
	int ok = f && fwrite("KRSX", 1, 4, f) == 4 && fwrite(hdr, 4, 2, f) == 2 &&
		 (!hdr[1] || fwrite(BupRam, 1, hdr[1], f) == hdr[1]);
	unsigned i;
	for (i = 0; ok && i < STATE_EXT_N; i++) {
		uint32_t n = state_ext_fn[i](NULL, 0);
		uint8_t *b = malloc(n);
		ok = b && (state_ext_fn[i](b, 1), fwrite(&n, 4, 1, f) == 1) && fwrite(b, 1, n, f) == n;
		free(b);
	}
	if (f && fclose(f))
		ok = 0;
	return ok;
}

/* returns 1 when applied, 0 when there is no file, -1 when it does not fit this build (nothing applied; note says
 * why) */
static inline int state_ext_read(const char *path, char *note, size_t n)
{
	FILE *f = fopen(path, "rb");
	char magic[4];
	uint32_t hdr[2], len[STATE_EXT_N];
	uint8_t *bup = NULL, *b[STATE_EXT_N] = { NULL };
	unsigned i;
	int ok;
	if (!f)
		return 0;
	ok = fread(magic, 1, 4, f) == 4 && !memcmp(magic, "KRSX", 4) && fread(hdr, 4, 2, f) == 2 && hdr[0] == 2 &&
	     (!hdr[1] || hdr[1] == backup_file_size);
	if (ok && hdr[1])
		ok = (bup = malloc(hdr[1])) && fread(bup, 1, hdr[1], f) == hdr[1];
	for (i = 0; ok && i < STATE_EXT_N; i++)
		ok = fread(&len[i], 4, 1, f) == 1 && len[i] == state_ext_fn[i](NULL, 0) && (b[i] = malloc(len[i])) &&
		     fread(b[i], 1, len[i], f) == len[i];
	fclose(f);
	if (ok) {
		if (bup && BupRam)
			memcpy(BupRam, bup, hdr[1]);
		for (i = 0; i < STATE_EXT_N; i++)
			state_ext_fn[i](b[i], 0);
		snprintf(note, n, "backup RAM %u bytes, system %u, VDP1 %u, sound %u, SH-2s %u+%u bytes",
			 bup && BupRam ? (unsigned)hdr[1] : 0u,
			 (unsigned)len[0], (unsigned)len[1], (unsigned)len[2], (unsigned)len[3], (unsigned)len[4]);
	} else
		snprintf(note, n, "not used: not a version 2 file of this build");
	free(bup);
	for (i = 0; i < STATE_EXT_N; i++)
		free(b[i]);
	return ok ? 1 : -1;
}
#endif
