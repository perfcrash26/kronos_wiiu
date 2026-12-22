/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr_gpu: the renderer's GPU adapter on gxcore (contract in gxr_gpu.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gxcore/gxcore.h"
#ifdef GXC_BACKEND_GX2
#include "gxcore/gx2.h"
#endif
#include "gxr_gpu.h"
#include "gxr_int.h"

struct gxr_dbg gxr_dbg;
static gxc_prog *prog[GXR_P_N];
static int from_text;
static int up;

void gxr_dbg_set(int gxinv)
{
	gxr_dbg.verify = (gxinv & 32) != 0;
	gxr_dbg.layers = (gxinv & 128) != 0;
	gxr_dbg.nbg = (gxinv >> 8) & 15;
	gxr_dbg.cmp = (gxinv >> 12) & 15;
	gxr_dbg.present_sync = (gxinv >> 16) & 1;
	gxc_present_set_scale((enum gxc_present_scale)((gxinv >> 17) & 3));
}

void gxr_gpu_shaders_from_text(int on)
{
	from_text = on;
}

const char *gxr_gpu_backend(void)
{
	return gxc_backend_name();
}

gxc_prog *gxr_prog(enum gxr_prog_id id)
{
	return id < GXR_P_N ? prog[id] : NULL;
}

uint64_t gxr_gpu_draws(void)
{
	return gxc_gx_stats_get().draws;
}

unsigned gxr_gpu_stream_waits(void)
{
#ifdef GXC_BACKEND_GX2
	struct gxc_stream *s = gxc_gx_stream();
	return s ? (unsigned)gxc_stream_stats_get(s)->waits : 0u;
#else
	return 0;
#endif
}

/* one program: the .gsh when its source hash matches the text (GX2), else the text (GL; GX2 diag builds) */
static gxc_prog *make(enum gxr_prog_id id)
{
	const struct gxr_shader_src *s = &gxr_shader_src[id];
	gxc_prog_desc d;
	memset(&d, 0, sizeof(d));
	d.name = s->name;
	d.vs = s->vs;
	d.fs = s->fs;
	d.layout = s->layout;
	d.samplers = s->samplers;
#ifdef GXC_BACKEND_GX2
	{
		uint64_t h = gxr_shader_hash(gxc_prelude_text(GXC_PRELUDE_GX2, 0), s->vs, s->fs);
		if (h != gxr_gsh_src_hash[id])
			gxr_log("GXR ERROR: %s: stale .gsh (text %016llx, gsh %016llx): run wiiu/video/shaders/build-gsh.sh%s",
				s->name, (unsigned long long)h, (unsigned long long)gxr_gsh_src_hash[id],
				gxc_gx2_runtime_compiler_available() ? "; compiling the text" : "");
		else if (!from_text || !gxc_gx2_runtime_compiler_available())
			d.gsh = gxr_gsh[id];
	}
#endif
	return gxc_prog_create(&d);
}

int gxr_gpu_init(void)
{
	unsigned i;
	if (up)
		return 1;
	if (!gxc_gl_context_surfaceless()) {
		gxr_log("GXR ERROR: no EGL / GL context");
		return 0;
	}
#ifdef GXC_BACKEND_GX2
	if (!gxc_device_init(GXC_DEVICE_OWN_WHB))
#else
	{
		/* KRONOS_GX_LATTE=1/2 (x86 test mode): divisions as Latte does them (gxcore prelude.h) */
		const char *e = getenv("KRONOS_GX_LATTE");
		if (e && (*e == '1' || *e == '2')) {
			gxc_prelude_set_latte_div(*e - '0');
			gxr_log("GXR KRONOS_GX_LATTE=%c: Latte-like divisions in every program", *e);
		}
	}
	if (!gxc_device_init(0))
#endif
	{
		gxr_log("GXR ERROR: gxc_device_init");
		return 0;
	}
	for (i = 0; i < GXR_P_N; i++)
		if (!(prog[i] = make((enum gxr_prog_id)i))) {
			gxr_log("GXR ERROR: program %s", gxr_shader_src[i].name);
			return 0;
		}
	up = 1;
	return 1;
}

void gxr_gpu_quiesce(void)
{
	gxc_device_quiesce();
}

void gxr_gpu_shutdown(void)
{
	gxc_device_shutdown();
}

/* ---- GPU frame timer (measurement builds only: gxr_gpu.h) ---- */
#if KR_MEASURE
static const char *const ts_names[GXR_TS_N] = { "start", "upload", "compose", "present_draw", "scan_copy", "swap" };
static gxc_frame_timer *ts;
static int ts_on;

void gxr_ts_enable(int on)
{
	ts_on = on;
	if (on && !ts && (ts = gxc_frame_timer_create(ts_names, GXR_TS_N))) {
		gxc_frame_timer_add_span(ts, "present", GXR_TS_COMPOSED, GXR_TS_PRESENTED);
		gxc_frame_timer_busy_from(ts, GXR_TS_UPLOADED);
	}
}

struct gxc_frame_timer *gxr_ts_timer(void)
{
	return ts_on ? ts : NULL;
}

void gxr_ts_frame(void)
{
	if (ts_on)
		gxc_frame_timer_begin(ts);
}

void gxr_ts_mark(int stage)
{
	if (ts_on)
		gxc_frame_timer_mark(ts, (unsigned)stage);
}

/* the g1 GPU line (gx_ts_report then): upload / compose / present, busy from the upload mark (lo) and from the frame
   start (hi); then the present split */
void gxr_ts_report(char *buf, unsigned size)
{
	gxc_frame_timer_summary s;
	const gxc_ft_stat *u, *c, *p, *pd, *sc, *sw;
	if (!size)
		return;
	buf[0] = 0;
	if (!ts_on || !ts)
		return;
	gxc_frame_timer_summary_get(ts, &s);
	if (!s.available || !s.frames || s.cycles_per_us <= 0) {
		snprintf(buf, size, "frames=0 invalid=%u late=%u (no valid GPU timestamps: Cemu gives none)", s.invalid, s.late);
		return;
	}
	u = &s.stage[GXR_TS_UPLOADED];
	c = &s.stage[GXR_TS_COMPOSED];
	pd = &s.stage[GXR_TS_PDRAWN];
	sc = &s.stage[GXR_TS_PCOPIED];
	sw = &s.stage[GXR_TS_PRESENTED];
	p = &s.span[0];
	snprintf(buf, size,
		 "frames=%u upload_ms=%.2f/%.2f/%.2f compose_ms=%.2f/%.2f/%.2f present_ms=%.2f/%.2f/%.2f gpu_busy_lo_pct=%.1f "
		 "gpu_busy_hi_pct=%.1f cycles_per_us=%.2f invalid=%u late=%u present_draw_ms=%.2f/%.2f/%.2f "
		 "scan_copy_ms=%.2f/%.2f/%.2f swap_ms=%.2f/%.2f/%.2f",
		 s.frames, u->p50, u->p90, u->max, c->p50, c->p90, c->max, p->p50, p->p90, p->max, s.busy_from_pct,
		 s.busy_pct, s.cycles_per_us, s.invalid, s.late, pd->p50, pd->p90, pd->max, sc->p50, sc->p90, sc->max,
		 sw->p50, sw->p90, sw->max);
}
#endif	/* KR_MEASURE */
