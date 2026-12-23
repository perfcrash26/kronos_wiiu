/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr_present: Kronos's frame pacing on gxcore's present (gxcore gx.h gxc_present / gxc_present_try). One module owns
 * every present (game pictures and the player's screens) and the policy; gxcore only says whether a flip is pending.
 *
 * Modes (bench pres=<n>; the player uses GXR_PRES_DEFAULT):
 *   0 BLOCK    gxc_present: waits for the previous flip before drawing and for the GPU after the swap (WHBGfx's
 *              order; Exp2 and g1 builds). Core 0 sleeps up to a frame per present.
 *   1 REPLACE  gxc_present_try: never waits. Busy (a flip pending): the picture stays pending and is presented as soon
 *              as the flip is done (gxr_present_poll, between events and while idle); a newer compose replaces it
 *              (the older picture is never shown: counted as replaced).
 *   2 DROP     as REPLACE, but a frame is not composed while a flip is pending (gxr_present_want_compose = 0: counted
 *              skipped_flip): no compose work for pictures that would be replaced.
 * The back-pressure rule stays in gxr_replay.c (a compose with a later one already queued is skipped, all modes).
 * Thread: the render thread. */
#ifndef GXR_PRESENT_H
#define GXR_PRESENT_H
#include <stdint.h>
#include "gxcore/gx.h"

enum { GXR_PRES_BLOCK = 0, GXR_PRES_REPLACE = 1, GXR_PRES_DROP = 2 };
#define GXR_PRES_DEFAULT GXR_PRES_BLOCK

void gxr_present_mode(int mode);	/* before the game runs (bench option) */
/* TV picture size, gxcore enum gxc_present_tv (0 auto, 1 1080p, 2 720p, 3 480p); before the game runs (bench tv=); applied
 * on the render thread at the next present */
void gxr_present_tv(int tv);
int gxr_present_get_mode(void);
int gxr_present_want_compose(void);	/* 0: DROP and a flip is pending (the caller skips this compose) */
/* a composed game picture (the timer's COMPOSED mark is done): presented now, or kept pending (REPLACE / DROP) */
void gxr_present_frame(gxc_tex *t);
/* the player's screens: t shown at once (blocking; a pending game picture is dropped); game: t is a game picture (the
 * last one, back after a menu), shown at its display shape */
void gxr_present_ui(gxc_tex *t, int game);
/* a pending picture goes out when the flip is done; cheap to call often (checks the flip at most every 500 us) */
void gxr_present_poll(void);
/* forget a pending picture (its texture is about to go) */
void gxr_present_drop(void);

struct gxr_present_stats {
	uint64_t frames;	/* gxr_present_frame calls */
	uint64_t presented;	/* game pictures presented (at once or later) */
	uint64_t deferred;	/* presented later (were pending) */
	uint64_t replaced;	/* pending pictures replaced by a newer one, never shown */
	uint64_t skipped_flip;	/* DROP: composes skipped while a flip was pending */
	uint64_t busy;		/* gxc_present_try BUSY returns */
	uint64_t wait_us;	/* CPU time inside gxcore's present calls (BLOCK: flip + GPU waits) */
	uint64_t last_us;	/* the last gxr_present_frame call's present time (census) */
};
extern struct gxr_present_stats gxr_present_stats;
/* "pres=<mode> frames= presented= deferred= replaced= skipped_flip= busy= present_cpu_ms_mean=" */
void gxr_present_report(char *buf, unsigned size);

#endif
