/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr_replay: the render thread (see gxr.h and wiiu/DESIGN-WiiU.md).
 *
 * It consumes the recorded stream in order. VDP2 RAM pages go into a CPU shadow (back screen, checks) and, by draws,
 * into the GPU copy; colour-RAM versions into the colour-RAM texture (gxr_vdp2.c); the last VDP2_FRAME's per-line
 * registers and colour-RAM line map are kept. At COMPOSE, with present=1, gxr_vdp2_compose draws the picture (
 * bitmap NBG0/NBG1 + back screen, priority, colour calculation, colour offset; display off = black). The picture is
 * then presented (Wii U: TV + GamePad; x86: nothing) and, on the shot frames, read back, hashed and written as a PPM,
 * together with a Kronos-GL model picture (PICTUREKM, its documented rounding quirks; oracle comparison only).
 * VDP1 events are only counted (which framebuffer holds drawings: the frame classification). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "vdp2.h"
#include "vdp_rec.h"
#include "gxr.h"
#include "gxcore/gx.h"
#include "gxcore/log.h"
#include "gxr_int.h"
#include "gxr_gpu.h"
#include "gxr_present.h"
#include "krcensus.h"	/* the graphics census (bench census=1): counts only */

#ifdef VREC_WIIU
#include <malloc.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#else
#include <pthread.h>
#include <time.h>
#endif

/* ---- log ---- */
static void log_stderr(const char *line)
{
	fprintf(stderr, "%s\n", line);
}
static void (*log_fn)(const char *) = log_stderr;

void gxr_set_log(void (*fn)(const char *line))
{
	log_fn = fn ? fn : log_stderr;
	gxc_set_log(log_fn);
}

void gxr_log(const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	log_fn(buf);
}
#define glog gxr_log

/* ---- options (frontend) ---- */
static int opt_present, opt_shot_every;
static uint32_t opt_shot_from;

void gxr_bench_shot_from(int frame)
{
	opt_shot_from = frame > 0 ? (uint32_t)frame : 0;
}

/* gpu_ts=1: GPU timestamps per composed frame (gxr_gpu.h gxr_ts_*), a "GPU" line with every report */
static int opt_gpu_ts, ts_need_start = 1;
static volatile int ts_report_frame = -1;	/* set by gxr_bench_report, logged by the render thread */
void gxr_bench_gpu_ts(int on)
{
	opt_gpu_ts = on;
}
static unsigned dbg_ev[VREC_COUNT];	/* events consumed since the last UPLCHK check */
void gxr_bench_gx_invalidate(int mode)
{
	gxr_dbg_set(mode);	/* debug switches (gxr_gpu.h) */
}

void gxr_bench_present_tv(int tv)
{
	gxr_present_tv(tv);
}

void gxr_bench_present_mode(int mode)
{
	gxr_present_mode(mode);
}

void gxr_bench_shaders_from_text(int on)
{
	gxr_gpu_shaders_from_text(on);
}

void gxr_bench_bitmap_ls(int on)
{
	gxr_bmp_ls_linear = on;
}
static char opt_shot_dir[400], opt_label[64] = "run";

void gxr_bench_options(int present, int shot_every, const char *shot_dir, const char *label)
{
	opt_present = present;
	opt_shot_every = shot_every;
	snprintf(opt_shot_dir, sizeof(opt_shot_dir), "%s", shot_dir ? shot_dir : "");
	snprintf(opt_label, sizeof(opt_label), "%s", label ? label : "run");
}

/* ---- consumer state ---- */
static volatile int stop_thread;	/* gxr_final_shutdown */
static volatile int frozen, busy, thread_done;	/* gxr_freeze; an event in progress; the thread has ended */
static volatile int quiesced;	/* frozen and the GPU has finished (gxr_gpu_quiesce on the render thread) */
static int started;	/* gxr_start */
static uint64_t seen[VREC_COUNT];
static uint64_t busy_ticks, compose_ticks, present_ticks;	/* render thread CPU: all work, compose(), the present */
static uint32_t composed, skipped, shots, compose_seen;
static volatile int ui_on;	/* a player menu picture is up (gxr_ui_show): composed game pictures are not presented */

/* VDP2 as the render side knows it (gxr_int.h) */
uint8_t gxr_vram[0x100000];
Vdp2 gxr_lines[270];
int32_t gxr_cram_line[270];
uint32_t gxr_n_lines, gxr_frame_pal;
uint8_t gxr_cram[GXR_CRAM_ROWS][4096];
uint32_t gxr_vdp1_tvmr;
int gxr_cram_live_dirty;
static uint32_t have_frame, cram_versions_frame;
static uint32_t vgen[256], vgen_now;	/* VDP2 RAM page upload generations (VRAMCHK) */
static double cost_setup_ms, cost_issue_ms, cost_done_ms;	/* shot frames: CPU setup, issue, GPU done (x86) */
static uint32_t cost_n;

/* VDP1, for the frame classification: draw commands and CPU-written rows per framebuffer since its last erase */
static uint32_t vdp1_draws[2], vdp1_cpu_rows[2];

static void sleep_a_little(void)
{
#ifdef VREC_WIIU
	OSSleepTicks(OSMicrosecondsToTicks(500));
#else
	struct timespec ts = { 0, 500000 };
	nanosleep(&ts, NULL);
#endif
}

/* ---- GPU side ---- */
int gxr_gpu_up;
#define gpu_up gxr_gpu_up
static volatile int gpu_tried;	/* gpu_init has returned (either way): the player's menus wait for it */
static gxc_tex *t_out, *t_model;		/* the composed picture; the Kronos-GL model picture (shot frames) */
/* the player's recording note: a small red square at the picture's top right while a scene records (after the
   bench shot read-back; the player's read-backs of the picture show it) */
volatile int gxr_rec_mark;
static gxc_tex *t_rec;
static unsigned out_w, out_h;
static uint8_t *pix;			/* read-back, RGBA */

static int gpu_init(void)
{
	uint64_t t0 = vrec_ticks();
	if (!gxr_gpu_init())	/* x86: the thread's EGL surfaceless GL context first */
		return 0;
	pix = (uint8_t *)malloc(704 * 512 * 4);
	if (!gxr_vdp2_init() || !pix) {
		glog("GXR ERROR: vdp2 programs/textures");
		return 0;
	}
	if (!gxr_vdp1_init()) {
		glog("GXR ERROR: vdp1 programs/textures");
		return 0;
	}
	/* the present program and screen targets too, now, while the heap is unfragmented (a first present after the shot
	   read-backs had CafeGLSL crash in Cemu): a border-only frame */
	gxr_present_ui(NULL, 0);
	glog("GXR gpu up: backend=%s pres=%d in %.1f ms", gxr_gpu_backend(), gxr_present_get_mode(),
	     vrec_ticks_us(vrec_ticks() - t0) / 1000.0);
	return 1;
}

/* the display size from TVMD (as Kronos's Vdp2SetResolution) and the output lines per register line */
static void display_size(uint16_t tvmd, int is_pal, unsigned *w, unsigned *h, unsigned *rep)
{
	static const unsigned widths[8] = { 320, 352, 640, 704, 320, 352, 640, 704 };
	unsigned hh;
	switch ((tvmd >> 4) & 3) {
	case 0: hh = 224; break;
	case 1: hh = 240; break;
	case 2: hh = 256; break;
	default: hh = is_pal ? 256 : 224; break;
	}
	*w = widths[tvmd & 7];
	*rep = ((tvmd >> 6) & 3) == 3 ? 2 : 1;
	*h = hh * *rep;
}

static uint64_t fnv64(uint64_t h, const uint8_t *p, size_t n)
{
	while (n--) {
		h ^= *p++;
		h *= 0x100000001b3ull;
	}
	return h;
}

/* read back, hash, PPM. tag: "PICTURE" (the picture) or "PICTUREKM" (Kronos-GL model); PPM suffix "" or "km" */
static void picture(gxc_tex *t, uint32_t frame, const char *tag, const char *suffix, const struct gxr_frame_info *fi,
		    uint32_t vdp1)
{
	const Vdp2 *r = &gxr_lines[0];
	uint64_t h = 0xcbf29ce484222325ull;
	unsigned i;
	uint8_t *rgb;
	if (!gxc_readback(t, pix, out_w * 4)) {
		glog("GXR ERROR: read-back f=%u", (unsigned)frame);
		return;
	}
	/* RGB rows from the top, as the PPM (and the reference runner's PPMs) hold them */
	rgb = pix;
	for (i = 0; i < out_w * out_h; i++) {
		rgb[i * 3 + 0] = pix[i * 4 + 0];
		rgb[i * 3 + 1] = pix[i * 4 + 1];
		rgb[i * 3 + 2] = pix[i * 4 + 2];
	}
	h = fnv64(h, rgb, (size_t)out_w * out_h * 3);
	/* the frame classification: layers drawn, what else is on (GXR_X_* bits), VDP1 drawings in the frame shown */
	glog("%s %s f=%u w=%u h=%u fnv=%016llx px0=%02x%02x%02x layers=%u other=%04x fmt=%u/%u vdp1=%u cramv=%u/%u "
	     "feat=%06x fmt23=%u/%u "
	     "bgon=%04x chctla=%04x chctlb=%04x bmpna=%04x prina=%04x prinb=%04x ccctl=%04x clofen=%04x clofsl=%04x "
	     "ramctl=%04x sfccmd=%04x sfprmd=%04x scrctl=%04x mzctl=%04x wctl=%04x/%04x/%04x/%04x lnclen=%04x "
	     "sdctl=%04x bktau=%04x tvmd=%04x spctl=%04x prisa=%04x vdp1tvmr=%x",
	     tag, opt_label, (unsigned)frame, out_w, out_h, (unsigned long long)h, rgb[0], rgb[1], rgb[2],
	     fi->layers, fi->other | (vdp1 ? GXR_X_VDP1 : 0), fi->fmt[0], fi->fmt[1], (unsigned)vdp1,
	     (unsigned)fi->cram_max, (unsigned)cram_versions_frame, fi->feat, fi->fmt[2], fi->fmt[3], r->BGON,
	     r->CHCTLA, r->CHCTLB, r->BMPNA, r->PRINA, r->PRINB, r->CCCTL, r->CLOFEN, r->CLOFSL, r->RAMCTL, r->SFCCMD,
	     r->SFPRMD, r->SCRCTL, r->MZCTL, r->WCTLA, r->WCTLB, r->WCTLC, r->WCTLD, r->LNCLEN, r->SDCTL, r->BKTAU,
	     r->TVMD, r->SPCTL, r->PRISA, (unsigned)gxr_vdp1_tvmr);
	shots++;
	if (opt_shot_dir[0]) {
		char path[600];
		FILE *f;
		snprintf(path, sizeof(path), "%s/%s%s_f%05u.ppm", opt_shot_dir, opt_label, suffix, (unsigned)frame);
		f = fopen(path, "wb");
		if (f) {
			fprintf(f, "P6\n%u %u\n255\n", out_w, out_h);
			fwrite(rgb, 3, (size_t)out_w * out_h, f);
			fclose(f);
		}
	}
}

/* where the render thread is (reported by the emulation thread when the ring stays full: vrec_stall_hook) */
static volatile int stage;		/* 0 consume, 1 target re-create, 3 draw, 4 read-back, 5 present */
static volatile uint32_t stage_frame;

static void stall_report(double waited_s)
{
	glog("GXR STALL ring full for %.1f s: render stage=%d frame=%u composed=%u", waited_s, stage,
	     (unsigned)stage_frame, composed);
}

static void compose(const struct vrec_compose *c)
{
	unsigned w, h, rep;
	/* shot frames: every Nth, and the frame before it (Kronos-GL presents some pictures one frame late: the
	   comparison checks frame N's reference against our N-1 too) */
	int shot = opt_shot_every && c->frame && c->frame >= opt_shot_from &&
		   (c->frame % opt_shot_every == 0 || (opt_shot_every > 2 && (c->frame + 1) % opt_shot_every == 0));
	uint64_t t0;
	struct gxr_frame_info fi;
	uint32_t vdp1 = vdp1_draws[c->readframe & 1] + vdp1_cpu_rows[c->readframe & 1];
	uint64_t present_t = 0;
	compose_seen++;
	if (!gpu_up || !have_frame)
		return;
	/* back-pressure (design 1.5): a later compose is already queued and nobody wants this picture */
	if (!shot && vrec_stats.events[VREC_COMPOSE] > compose_seen) {
		skipped++;
		return;
	}
	/* pacing (gxr_present.h, pres=2): no compose while the last picture waits for its flip */
	if (!shot && !ui_on && !gxr_present_want_compose())
		return;
	t0 = vrec_ticks();
	display_size(gxr_lines[0].TVMD, (int)gxr_frame_pal, &w, &h, &rep);
	if (!t_out || w != out_w || h != out_h) {
		stage = 1;
		gxr_present_drop();	/* a pending picture must not outlive its texture */
		gxc_tex_destroy(t_out);
		gxc_tex_destroy(t_model);
		t_out = gxc_tex_create(w, h, GXC_RGBA8, GXC_TEX_TARGET);
		t_model = gxc_tex_create(w, h, GXC_RGBA8, GXC_TEX_TARGET);
		out_w = w;
		out_h = h;
		if (!t_out || !t_model)
			return;
	}
	stage_frame = c->frame;
	stage = 3;
	{
		uint64_t ta = vrec_ticks();
		gxr_ts_mark(GXR_TS_UPLOADED);
		gxr_vdp1_flush();
		gxr_vdp2_compose(t_out, w, h, rep, c->display_on != 0, 0, gxr_vdp1_fb(c->readframe), &fi);
		gxr_ts_mark(GXR_TS_COMPOSED);
		if (shot) {
			/* cost (x86 mirror: llvmpipe, not Latte numbers): CPU parameter setup, all calls issued, picture done */
			uint64_t tb = vrec_ticks();
			gxc_readback(t_out, pix, out_w * 4);
			cost_setup_ms += fi.cpu_setup_ms;
			cost_issue_ms += vrec_ticks_us(tb - ta) / 1000.0;
			cost_done_ms += vrec_ticks_us(vrec_ticks() - ta) / 1000.0;
			cost_n++;
		}
	}
	composed++;
	if (shot) {
		struct gxr_frame_info fk;
		stage = 4;
		picture(t_out, c->frame, "PICTURE", "", &fi, vdp1);
		if (gxr_dbg.layers && opt_shot_dir[0])
			gxr_vdp2_dump_layers(opt_shot_dir, opt_label, c->frame);
		stage = 3;
		gxr_vdp2_compose(t_model, w, h, rep, c->display_on != 0, 1, gxr_vdp1_fb(c->readframe), &fk);
		stage = 4;
		picture(t_model, c->frame, "PICTUREKM", "km", &fk, vdp1);
		{
			int first;
			char d[160];
			unsigned bad = gxr_vdp2_check_vram(gxr_vram, 128, &first, d, sizeof(d));
			if (bad || opt_shot_every <= 5)
				glog("GXR VRAMCHK %s f=%u gpu_copy_bad_pages=%u first=%d %s gen=%u/%u stream_waits=%u", opt_label, (unsigned)c->frame,
				     bad, first, d, first >= 0 ? (unsigned)vgen[first] : 0u, (unsigned)vgen_now, gxr_gpu_stream_waits());
			bad = gxr_vdp1_check_ram(&first, d, sizeof(d));
			if (bad)
				glog("GXR VDP1RAMCHK %s f=%u gpu_copy_bad_pages=%u first=%d %s", opt_label, (unsigned)c->frame,
				     bad, first, d);
		}
	}
	stage = 5;
	if (gxr_rec_mark && out_w > 24) {
		if (!t_rec && (t_rec = gxc_tex_create(8, 8, GXC_RGBA8, GXC_TEX_TARGET))) {
			gxc_set_target(t_rec);
			gxc_clear(0.9f, 0.05f, 0.05f, 1.0f);
		}
		if (t_rec)
			gxc_copy_rect(t_out, (int)out_w - 14, 6, t_rec, 0, 0, 8, 8);
	}
	if (!ui_on) {	/* a player menu is up (gxr_ui_show): it keeps the screen */
		uint64_t tp = vrec_ticks();
		gxr_present_frame(t_out);	/* pacing policy: gxr_present.h */
		present_t = vrec_ticks() - tp;
		present_ticks += present_t;
	} else {	/* the frame record ends here (no present) */
		gxr_ts_mark(GXR_TS_PDRAWN);
		gxr_ts_mark(GXR_TS_PCOPIED);
		gxr_ts_mark(GXR_TS_PRESENTED);
	}
	ts_need_start = 1;
	stage = 0;
	compose_ticks += vrec_ticks() - t0;
	if (krc_on) {
		struct krc_compose k;
		k.layers = fi.layers;
		k.other = fi.other;
		k.feat = fi.feat;
		k.cram_max = fi.cram_max;
		memcpy(k.fmt, fi.fmt, sizeof(k.fmt));
		krc_rt_compose(&k, vrec_ticks_us(present_t));
	}
}

/* the GPU timestamps: the report gxr_bench_report asked for, and the start of the next frame's GPU work */
static void consume_gpu_ts(void)
{
	if (ts_report_frame >= 0 && gpu_up) {	/* gxr_bench_report asked: the GPU window, from this thread */
		char l[400];
		gxr_ts_report(l, sizeof(l));
		if (l[0])
			glog("GPU %s f=%d %s", opt_label, ts_report_frame, l);
		ts_report_frame = -1;
	}
	if (ts_need_start && gpu_up) {	/* the first event after a present starts the next frame's GPU work */
		gxr_ts_enable(opt_gpu_ts);
		gxr_ts_frame();
		ts_need_start = 0;
	}
}

/* VREC_VDP2_PAGES: VDP2 RAM pages to the shadow and the GPU (and the upload check of gxinv verify) */
static void consume_vdp2_pages(const struct vrec_hdr *e)
{
	const uint32_t *p = (const uint32_t *)(e + 1);
	uint32_t n = *p++, i;
	for (i = 0; i < n; i++, p += 1 + 1024)
		if (p[0] < 256) {
			memcpy(gxr_vram + p[0] * 4096, p + 1, 4096);
			vgen[p[0]] = ++vgen_now;
			if (gpu_up)
				gxr_vdp2_vram_page(p[0], (const uint8_t *)(p + 1));
			if (gpu_up && gxr_dbg.verify && vgen_now >= 130 && vgen_now <= 260) {
				static unsigned last_bad;
				int first;
				char d[400];
				unsigned bad = gxr_vdp2_check_vram(gxr_vram, 128, &first, d, sizeof(d));
				if (bad != last_bad)
					glog("GXR UPLCHK gen=%u page=%u frame=%u bad=%u first=%d %s events since: v1pages=%u cmd=%u erase=%u swap=%u v2pages=%u v2frame=%u cram=%u compose=%u", (unsigned)vgen_now, (unsigned)p[0],
					     (unsigned)seen[VREC_FRAME], bad, first, d, dbg_ev[VREC_VDP1_PAGES], dbg_ev[VREC_VDP1_CMD], dbg_ev[VREC_VDP1_ERASE], dbg_ev[VREC_VDP1_SWAP], dbg_ev[VREC_VDP2_PAGES], dbg_ev[VREC_VDP2_FRAME], dbg_ev[VREC_CRAM_VERSION], dbg_ev[VREC_COMPOSE]);
				memset(dbg_ev, 0, sizeof(dbg_ev));
				last_bad = bad;
			}
		}
}

/* VREC_CRAM_VERSION: a colour-RAM row to the shadow (and the GPU but for the live row) */
static void consume_cram_version(const struct vrec_hdr *e)
{
	const uint32_t *p = (const uint32_t *)(e + 1);
	if (p[0] != GXR_CRAM_LIVE)
		cram_versions_frame++;
	if (p[0] < GXR_CRAM_ROWS) {
		/* colour RAM is Kronos's T2 memory (native 16-bit words): Saturn byte order on the Wii U, swapped
		   in each word on a little-endian host (memory.h T2ReadWord); the shadow and the GPU row hold
		   Saturn order */
		uint8_t *c = gxr_cram[p[0]];
#ifdef WORDS_BIGENDIAN
		memcpy(c, p + 1, 4096);
#else
		const uint8_t *s = (const uint8_t *)(p + 1);
		unsigned i;
		for (i = 0; i < 4096; i += 2) {
			c[i] = s[i + 1];
			c[i + 1] = s[i];
		}
#endif
		/* the live row reaches the GPU only when a layer reads it (gxr_vdp2_compose): fewer upload draws */
		if (gpu_up && p[0] != GXR_CRAM_LIVE)
			gxr_vdp2_cram_version(p[0], c);
		if (p[0] == GXR_CRAM_LIVE)
			gxr_cram_live_dirty = 1;
	}
}

static void consume(const struct vrec_hdr *e)
{
	consume_gpu_ts();
	if (e->type < VREC_COUNT)
		seen[e->type]++;
	if (gxr_dbg.verify && e->type < VREC_COUNT)
		dbg_ev[e->type]++;
	switch (e->type) {
	case VREC_VDP2_PAGES:
		consume_vdp2_pages(e);
		break;
	case VREC_CRAM_VERSION:
		consume_cram_version(e);
		break;
	case VREC_VDP1_LIST_BEGIN:
	case VREC_VDP1_LIST_END:
		if (e->size >= 12)
			gxr_vdp1_tvmr = ((const uint32_t *)(e + 1))[2];	/* struct vrec_vdp1_list: tvmr third */
		break;
	case VREC_VDP2_FRAME: {
		const struct vrec_vdp2_frame *f = (const struct vrec_vdp2_frame *)(e + 1);
		if (f->vdp2_size == sizeof(Vdp2) && f->lines > 0 && f->lines <= 270) {
			memcpy(gxr_lines, f + 1, f->lines * sizeof(Vdp2));
			memcpy(gxr_cram_line, (const uint8_t *)(f + 1) + f->lines * sizeof(Vdp2), f->lines * 4);
			gxr_n_lines = f->lines;
			gxr_frame_pal = f->is_pal;
			have_frame = 1;
		}
		break;
	}
	case VREC_VDP1_PAGES:
		gxr_vdp1_pages((const uint32_t *)(e + 1));
		break;
	case VREC_VDP1_CMD:
		/* payload: vid_gx2.c's struct vrec_vdp1_cmd_ev, the draw frame last */
		if (e->arg <= VREC_K_LINE && e->size >= 4) {
			vdp1_draws[((const uint32_t *)(e + 1))[e->size / 4 - 1] & 1]++;
			gxr_vdp1_cmd(e->arg, e + 1, e->size);
		}
		break;
	case VREC_VDP1_ERASE: {
		uint32_t fr = ((const uint32_t *)(e + 1))[0] & 1;
		vdp1_draws[fr] = vdp1_cpu_rows[fr] = 0;
		gxr_vdp1_erase((const struct vrec_vdp1_erase *)(e + 1));
		break;
	}
	case VREC_VDP1_FB_CPU: {
		const uint32_t *p = (const uint32_t *)(e + 1);
		vdp1_cpu_rows[p[0] & 1] += p[1];
		gxr_vdp1_fb_cpu(p);
		break;
	}
	case VREC_FRAME:
		if (krc_on && e->size >= 4)
			krc_rt_frame(((const uint32_t *)(e + 1))[0], gxr_gpu_draws(), gxr_vdp1_stats.draws, gxr_vdp1_stats.copies,
				     gxr_vdp1_stats.endtabs);
		break;
	case VREC_COMPOSE:
		if (opt_present)
			compose((const struct vrec_compose *)(e + 1));
		cram_versions_frame = 0;
		break;
	default:
		break;
	}
}

/* ---- the player's screens (gxr.h gxr_ui_*): the frontend hands pictures over, this thread shows them ---- */
static uint32_t *ui_buf;			/* GXR_UI_W x GXR_UI_H, written by the frontend while ui_drawn == ui_seq */
static volatile uint32_t ui_seq, ui_drawn;	/* pictures handed over / shown (or hidden) */
static gxc_tex *t_ui;
static volatile uint32_t snap_req, snap_done;	/* gxr_ui_snapshot asks, this thread reads back */
static volatile int snap_ok;

static void ui_work(void)
{
	uint32_t s = __atomic_load_n(&ui_seq, __ATOMIC_ACQUIRE), q = snap_req;
	if (q != snap_done) {	/* the last composed picture into pix (the shot path's buffer; no frame runs now) */
		snap_ok = t_out && have_frame && gxc_readback(t_out, pix, out_w * 4);
		__atomic_store_n(&snap_done, q, __ATOMIC_RELEASE);
	}
	if (s == ui_drawn)
		return;
	if (ui_on && ui_buf) {
		if (!t_ui)
			t_ui = gxc_tex_create(GXR_UI_W, GXR_UI_H, GXC_RGBA8, 0);
		if (t_ui) {
			gxc_tex_upload(t_ui, 0, 0, GXR_UI_W, GXR_UI_H, ui_buf, GXR_UI_W * 4);
			gxr_present_ui(t_ui, 0);
		}
	} else if (t_out && have_frame)
		gxr_present_ui(t_out, 1);	/* back to the game's last picture */
	__atomic_store_n(&ui_drawn, s, __ATOMIC_RELEASE);
}

int gxr_ui_show(const uint32_t *rgba)
{
	int i;
	for (i = 0; i < 120000 && started && !gpu_tried; i++)	/* the thread compiles its programs first: up to 60 s */
		sleep_a_little();
	if (!started || !gpu_up)
		return 0;
	/* the previous picture must have been taken (it is copied from ui_buf); up to 2 s */
	for (i = 0; i < 4000 && __atomic_load_n(&ui_drawn, __ATOMIC_ACQUIRE) != ui_seq; i++)
		sleep_a_little();
	if (rgba) {
		if (!ui_buf && !(ui_buf = (uint32_t *)malloc(GXR_UI_W * GXR_UI_H * 4)))
			return 0;
		memcpy(ui_buf, rgba, GXR_UI_W * GXR_UI_H * 4);
	}
	ui_on = rgba != NULL;
	__atomic_store_n(&ui_seq, ui_seq + 1, __ATOMIC_RELEASE);
	return 1;
}

const uint8_t *gxr_ui_snapshot(unsigned *w, unsigned *h)
{
	int i;
	uint32_t q;
	if (!started || !gpu_up)
		return NULL;
	q = snap_req + 1;
	__atomic_store_n(&snap_req, q, __ATOMIC_RELEASE);
	for (i = 0; i < 4000 && __atomic_load_n(&snap_done, __ATOMIC_ACQUIRE) != q; i++)
		sleep_a_little();
	if (snap_done != q || !snap_ok)
		return NULL;
	*w = out_w;
	*h = out_h;
	return pix;
}

static void replay_loop(void)
{
	vrec_stall_hook = stall_report;
	if (opt_present)
		gpu_up = gpu_init();
	gpu_tried = 1;
	while (!stop_thread) {
		const struct vrec_hdr *e;
		uint64_t t0, dt;
		int type;
		if (frozen) {	/* the app is leaving (gxr_freeze): no GX2 call while ProcUI takes the foreground */
			if (!quiesced) {	/* but first let the GPU finish, while the app still owns it */
				if (gpu_up)
					gxr_gpu_quiesce();
				quiesced = 1;
			}
			sleep_a_little();
			continue;
		}
		if (gpu_up && (ui_seq != ui_drawn || snap_req != snap_done))
			ui_work();
		if (gpu_up)	/* a picture waiting for its flip (gxr_present.h: pres=1 / 2) */
			gxr_present_poll();
		busy = 1;
		e = vrec_peek();
		if (!e || frozen) {
			busy = 0;
			if (!e)
				sleep_a_little();
			continue;
		}
		t0 = vrec_ticks();
		type = e->type;
		consume(e);
		vrec_release(e);
		dt = vrec_ticks() - t0;
		busy_ticks += dt;
		if (krc_on)
			krc_rt_event(type, vrec_ticks_us(dt));
		busy = 0;
	}
	if (gpu_up) {	/* Wii U: after ProcUI released the foreground (gxr_final_shutdown) */
		log_fn("EXIT render thread: gx shutdown");
		gxr_gpu_shutdown();
		log_fn("EXIT render thread: gx down");
	}
	thread_done = 1;
}

/* the app is leaving (as the Yabause player's present_freeze): the render thread stops drawing and lets the GPU
   finish (gxr_gpu_quiesce) while the app still owns it; waits up to a second for that */
void gxr_freeze(void)
{
	int i;
	frozen = 1;
	if (!started)
		return;
	for (i = 0; i < 2000 && !quiesced; i++)
		sleep_a_little();
	log_fn(quiesced ? "EXIT render thread: GPU idle" : "EXIT render thread: GPU NOT idle after 1 s");
}

/* ---- thread ---- */

#ifdef VREC_WIIU
static OSThread thr;
static uint8_t *thr_stack;
#define THR_STACK (4u << 20)	/* CafeGLSL (Mesa) recurses deeply: compile on this thread */

static int thread_main(int argc, const char **argv)
{
	(void)argc;
	(void)argv;
	replay_loop();
	return 0;
}

int gxr_start(void)
{
	if (started)
		return 1;
	thr_stack = memalign(16, THR_STACK);
	if (!thr_stack || !OSCreateThread(&thr, thread_main, 0, NULL, thr_stack + THR_STACK, THR_STACK, 16,
					  OS_THREAD_ATTRIB_AFFINITY_CPU0))
		return 0;
	OSSetThreadName(&thr, "kronos render");
	OSResumeThread(&thr);
	started = 1;
	return 1;
}

void gxr_final_shutdown(void)
{
	int i;
	if (!started)
		return;
	stop_thread = 1;
	/* wait up to 3 s, never join: a stuck GX2 thread must not keep the app from leaving (Yabause present_gx2.c) */
	for (i = 0; i < 300 && !thread_done; i++)
		OSSleepTicks(OSMillisecondsToTicks(10));
	log_fn(thread_done ? "EXIT render thread ended" : "EXIT render thread did not end in 3 s");
	started = 0;
}
#else
static pthread_t thr;

static void *thread_main(void *arg)
{
	(void)arg;
	replay_loop();
	return NULL;
}

int gxr_start(void)
{
	if (started)
		return 1;
	if (pthread_create(&thr, NULL, thread_main, NULL))
		return 0;
	started = 1;
	return 1;
}

void gxr_final_shutdown(void)
{
	if (!started)
		return;
	stop_thread = 1;
	pthread_join(thr, NULL);
	started = 0;
}
#endif

void gxr_drain(void)
{
	while (started && vrec_used() != 0)
		sleep_a_little();
}

/* ---- frontend calls ---- */
void gxr_bench_frame(uint32_t frame)
{
	vrec_frame_mark(frame);
}

void gxr_bench_after_loadstate(void)
{
	uint32_t *out;
	vrec_invalidate_all();
	/* colour RAM too: the core re-syncs version 0 at line 0 only when colour RAM changed during the frame, so after a
	   load without colour-RAM writes the lines kept reading the pre-load palette (Sonic R race / Contra HUD garbled in
	   the Cemu state runs) */
	out = (uint32_t *)vrec_begin(VREC_CRAM_VERSION, 0, 4 + 0x1000);
	if (out) {
		out[0] = 0;
		memcpy(out + 1, Vdp2ColorRam, 0x1000);
		vrec_commit();
	}
}

void gxr_bench_report(const char *label, int frame)
{
	char line[900];
	uint64_t n = 0;
	int i;
	vrec_stats_line(line, sizeof(line));
	glog("VREC %s f=%d %s", label, frame, line);
	/* the render side's VRAM copy against the emulator's, for every page not written since its last VDP2_PAGES
	   (called between frames on the emulation thread; only while the render thread has nothing left to read) */
	if (started && vrec_used() == 0) {
		unsigned p, clean = 0, bad = 0;
		for (p = 0; p < 256; p++)
			if (!vrec_vdp2_dirty(p)) {
				clean++;
				if (memcmp(gxr_vram + p * 4096, Vdp2Ram + p * 4096, 4096))
					bad++;
			}
		glog("GXR %s f=%d vram_shadow clean_pages=%u mismatched=%u", label, frame, clean, bad);
	}
	for (i = 1; i < VREC_COUNT; i++)
		n += seen[i];
	glog("GXR %s f=%d consumed=%llu frames=%llu cmds=%llu compose=%llu composed=%u skipped=%u shots=%u "
	     "busy_ms=%.1f compose_ms_mean=%.3f present_wait_ms_mean=%.3f lag_kb=%.1f", label, frame, (unsigned long long)n,
	     (unsigned long long)seen[VREC_FRAME], (unsigned long long)seen[VREC_VDP1_CMD],
	     (unsigned long long)seen[VREC_COMPOSE], composed, skipped, shots, vrec_ticks_us(busy_ticks) / 1000.0,
	     composed ? vrec_ticks_us(compose_ticks) / 1000.0 / composed : 0.0,
	     composed ? vrec_ticks_us(present_ticks) / 1000.0 / composed : 0.0, vrec_used() / 1024.0);
	{	/* frame pacing (gxr_present.h): read here on the emulation thread, counters only */
		char pl[300];
		gxr_present_report(pl, sizeof(pl));
		glog("GXR %s f=%d present %s", label, frame, pl);
	}
	if (opt_gpu_ts)
		ts_report_frame = frame;
	if (cost_n)
		glog("GXR %s f=%d shot_cost n=%u setup_ms=%.3f issue_ms=%.3f done_ms=%.3f", label, frame, cost_n,
		     cost_setup_ms / cost_n, cost_issue_ms / cost_n, cost_done_ms / cost_n);
	{
		/* VDP1 on the render thread: per consumed frame (VREC_FRAME marks) */
		double nf = seen[VREC_FRAME] ? (double)seen[VREC_FRAME] : 1.0;
		const struct gxr_vdp1_stats *s = &gxr_vdp1_stats;
		glog("GXR %s f=%d vdp1 cmds=%llu draws=%llu copies=%llu endtabs=%llu skipped=%llu per_frame cmds=%.1f "
		     "draws=%.1f copies=%.1f lines=%.1f cpu_ms=%.3f", label, frame, (unsigned long long)s->cmds,
		     (unsigned long long)s->draws, (unsigned long long)s->copies, (unsigned long long)s->endtabs,
		     (unsigned long long)s->skipped, s->cmds / nf, s->draws / nf, s->copies / nf, s->lines / nf,
		     vrec_ticks_us(s->ticks) / 1000.0 / nf);
	}
}
