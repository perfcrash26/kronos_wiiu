/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr_present: frame pacing on gxcore's present (contract in gxr_present.h). */
#include <stdio.h>
#include "gxcore/clock.h"
#include "gxcore/gx.h"
#include "gxcore/stream.h"
#include "gxr.h"
#include "gxr_gpu.h"
#include "gxr_present.h"

struct gxr_present_stats gxr_present_stats;
static int mode = GXR_PRES_DEFAULT;
static int tv_want, tv_set;	/* gxc_present_tv: asked (any thread, before the game), set (render thread) */
static gxc_tex *pending;	/* REPLACE / DROP: a composed picture waiting for the flip */
static uint64_t next_poll_us;

void gxr_present_mode(int m)
{
	mode = m == GXR_PRES_REPLACE || m == GXR_PRES_DROP ? m : GXR_PRES_BLOCK;
}

void gxr_present_tv(int tv)
{
	tv_want = tv >= GXC_TV_AUTO && tv <= GXC_TV_480P ? tv : GXC_TV_AUTO;
}

int gxr_present_get_mode(void)
{
	return mode;
}

int gxr_present_want_compose(void)
{
	if (mode != GXR_PRES_DROP || !gxc_present_pending())
		return 1;
	gxr_present_stats.skipped_flip++;
	return 0;
}

static void after(void)
{
	if (gxr_dbg.present_sync)	/* A/B: the next frame starts on an idle GPU */
		gxc_fence_wait(gxc_fence_submit());
}

void gxr_display_size(unsigned w, unsigned h, unsigned *dw, unsigned *dh)
{
	*dw = w >= 640 ? w / 2 : w;
	*dh = h >= 400 ? h / 2 : h;
}

/* one present attempt with the timer marks of the current frame (when marks is set); game: t is a Saturn picture, shown
   at its display shape (gxr_display_size), else at its own size */
static int put(gxc_tex *t, int block, int marks, int game)
{
	uint64_t t0 = gxc_now_us(), dt;
	unsigned dw = 0, dh = 0;
	int r;
	if (tv_set != tv_want) {
		tv_set = tv_want;
		gxc_present_set_tv((enum gxc_present_tv)tv_set);
	}
	if (game && t)
		gxr_display_size(gxc_tex_width(t), gxc_tex_height(t), &dw, &dh);
	gxc_present_set_display_size(dw, dh);
	if (marks)
		gxc_present_marks(gxr_ts_timer(), GXR_TS_PDRAWN, GXR_TS_PCOPIED, GXR_TS_PRESENTED);
	r = block ? gxc_present(t) : gxc_present_try(t);
	dt = gxc_now_us() - t0;
	gxr_present_stats.wait_us += dt;
	gxr_present_stats.last_us += dt;
	if (r == GXC_PRESENT_BUSY)
		gxr_present_stats.busy++;
	else
		after();
	return r;
}

void gxr_present_frame(gxc_tex *t)
{
	gxr_present_stats.frames++;
	gxr_present_stats.last_us = 0;
	if (mode == GXR_PRES_BLOCK) {
		put(t, 1, 1, 1);
		gxr_present_stats.presented++;
		return;
	}
	if (pending) {		/* a newer picture: the pending one is never shown */
		gxr_present_stats.replaced++;
		pending = NULL;
	}
	if (put(t, 0, 1, 1) == GXC_PRESENT_DONE) {
		gxr_present_stats.presented++;
		return;
	}
	pending = t;
	next_poll_us = 0;
}

void gxr_present_ui(gxc_tex *t, int game)
{
	pending = NULL;
	put(t, 1, 0, game);
}

void gxr_present_poll(void)
{
	uint64_t now;
	if (!pending)
		return;
	now = gxc_now_us();
	if (now < next_poll_us)
		return;
	next_poll_us = now + 500;
	if (gxc_present_pending())
		return;
	if (put(pending, 0, 0, 1) == GXC_PRESENT_DONE) {
		gxr_present_stats.presented++;
		gxr_present_stats.deferred++;
		pending = NULL;
	}
}

void gxr_present_report(char *buf, unsigned size)
{
	const struct gxr_present_stats *s = &gxr_present_stats;
	snprintf(buf, size, "pres=%d tv=%d frames=%llu presented=%llu deferred=%llu replaced=%llu skipped_flip=%llu busy=%llu "
		 "present_cpu_ms_mean=%.3f", mode, tv_set, (unsigned long long)s->frames, (unsigned long long)s->presented,
		 (unsigned long long)s->deferred, (unsigned long long)s->replaced, (unsigned long long)s->skipped_flip,
		 (unsigned long long)s->busy, s->frames ? s->wait_us / 1000.0 / s->frames : 0.0);
}

void gxr_present_drop(void)
{
	pending = NULL;
}
