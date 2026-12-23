/* gxcore present on GX2 (gx.h): the guest picture scaled to fit (aspect kept, gxc_present_fit) on the TV and the
 * GamePad.
 *
 * Per screen, one full-screen pass: rt where 0 <= uv <= 1, the border colour around it, so every pixel is written once
 * and nothing is cleared. The pass draws into a colour buffer laid over WHBGfx's own TV / GamePad colour-buffer memory
 * (MEM1, the GPU's fast memory; WHBGfx itself draws nothing there for gxcore apps), then GX2CopyColorBufferToScanBuffer
 * copies it to the scan buffer. Both pictures are drawn before either scan copy: a scan copy changes GPU state behind
 * gxcore's back, and a GamePad picture drawn after the TV copy came out as the clear only on the console (Kronos).
 * When the TV and the GamePad have the same size (GXC_TV_480P) one picture serves both.
 *
 * TV size: AUTO leaves WHBGfx's scan buffer alone. Another size gets a scan buffer of gxcore's own (MEM2), set at the
 * next present and again after a ProcUI acquire (WHBGfx's acquire callback sets its own buffer back).
 *
 * gxc_gx2_present_path (gx2.h) switches back to the earlier path for A/B benches: OWN = MEM2 targets allocated by
 * gxcore, CLEAR = clear + picture quad. (Drawing into WHBGfx's colour buffers through WHBGfx's own buffer structs
 * showed only the clear in Cemu, Kronos 12-04; this file uses its own structs over the same memory.) */
#include <string.h>
#include <coreinit/cache.h>
#include <coreinit/memdefaultheap.h>
#include <gx2/display.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/state.h>
#include <gx2/swap.h>
#include <proc_ui/procui.h>
#include <whb/gfx.h>
#include "gxcore/clock.h"
#include "gxcore/device.h"
#include "gxcore/gx2.h"
#include "gxcore/log.h"
#include "gxcore/timer.h"
#include "internal.h"

#define BORDER (16 / 255.0f)
#define SCAN_FORMAT GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8

static gxc_prog *prog;
static enum gxc_present_scale scale;
static enum gxc_present_tv tv_want;
static unsigned path;
static unsigned disp_w, disp_h;	/* gxc_present_set_display_size: 0 = the texture's size */

struct screen {
	GX2ColorBuffer cb;	/* our view of the memory: the screen's size, RGBA8, default tiling */
	gxc_tex *t;		/* wrapped (WHBGfx's memory) or created (OWN) */
	int own;
};
static struct screen scr[2];	/* TV, GamePad */
static gxc_tex *shown[2];

/* the TV scan buffer: WHBGfx's (tv_scan NULL) or ours */
static void *tv_scan;
static uint32_t tv_scan_size;
static unsigned tv_w, tv_h;
static volatile int tv_lost;
static int acquire_registered;

void gxc_present_set_scale(enum gxc_present_scale s) { scale = s; }
void gxc_present_set_tv(enum gxc_present_tv tv) { tv_want = tv; }
void gxc_present_set_display_size(unsigned w, unsigned h)
{
	disp_w = w && h ? w : 0;
	disp_h = w && h ? h : 0;
}
void gxc_gx2_present_path(unsigned flags) { path = flags; }
gxc_tex *gxc_present_screen(enum gxc_screen s) { return (unsigned)s < 2 ? shown[s] : NULL; }

/* ---- TV scan buffer ---- */
static uint32_t on_acquire(void *u)
{
	(void)u;
	tv_lost = 1;
	return 0;
}

static GX2TVRenderMode tv_mode(unsigned h)
{
	return h >= 1080 ? GX2_TV_RENDER_MODE_WIDE_1080P : h >= 720 ? GX2_TV_RENDER_MODE_WIDE_720P : GX2_TV_RENDER_MODE_WIDE_480P;
}

/* after the flip wait (nothing scans a buffer we replace): sets tv_w / tv_h to the scan buffer in use */
static void tv_apply(void)
{
	const GX2Surface *whb = &WHBGfxGetTVColourBuffer()->surface;
	unsigned w = whb->width, h = whb->height;
	uint32_t size = 0, unk = 0;
	void *buf;
	switch (tv_want) {
	case GXC_TV_1080P: w = 1920; h = 1080; break;
	case GXC_TV_720P: w = 1280; h = 720; break;
	case GXC_TV_480P: w = 854; h = 480; break;
	default: break;
	}
	if (!tv_scan && w == whb->width && h == whb->height) {	/* WHBGfx's, untouched */
		tv_w = w;
		tv_h = h;
		return;
	}
	if (tv_scan && w == tv_w && h == tv_h) {
		if (tv_lost) {	/* WHBGfx set its buffer back */
			tv_lost = 0;
			GX2SetTVBuffer(tv_scan, tv_scan_size, tv_mode(h), SCAN_FORMAT, GX2_BUFFERING_MODE_DOUBLE);
			GX2SetTVScale(w, h);
		}
		return;
	}
	GX2CalcTVSize(tv_mode(h), SCAN_FORMAT, GX2_BUFFERING_MODE_DOUBLE, &size, &unk);
	buf = MEMAllocFromDefaultHeapEx(size, GX2_SCAN_BUFFER_ALIGNMENT);
	if (!buf) {
		gxc_log("gxc present: no memory for a %ux%u TV scan buffer (%u KB): keeping %ux%u", w, h, (unsigned)(size >> 10),
			tv_scan ? tv_w : whb->width, tv_scan ? tv_h : whb->height);
		if (!tv_scan) {
			tv_w = whb->width;
			tv_h = whb->height;
		}
		return;
	}
	memset(buf, 0, size);
	DCFlushRange(buf, size);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU, buf, size);
	if (!acquire_registered) {
		ProcUIRegisterCallback(PROCUI_CALLBACK_ACQUIRE, on_acquire, NULL, 10);
		acquire_registered = 1;
	}
	GX2DrawDone();
	GX2SetTVBuffer(buf, size, tv_mode(h), SCAN_FORMAT, GX2_BUFFERING_MODE_DOUBLE);
	GX2SetTVScale(w, h);
	if (tv_scan) {	/* the old one may be on screen until the next vsync */
		GX2WaitForVsync();
		GX2WaitForVsync();
		MEMFreeToDefaultHeap(tv_scan);
	}
	tv_scan = buf;
	tv_scan_size = size;
	tv_w = w;
	tv_h = h;
	tv_lost = 0;
	gxc_log("gxc present: TV %ux%u, own scan buffer %u KB", w, h, (unsigned)(size >> 10));
}

/* ---- screens ---- */
static void screen_release(struct screen *s)
{
	if (s->t)
		gxc_tex_destroy(s->t);	/* wrapped: the struct only; own: drains, frees */
	s->t = NULL;
}

/* s is a w x h RGBA8 target: over `whb`'s memory when it fits (and not OWN), else allocated */
static int screen_fit(struct screen *s, const GX2ColorBuffer *whb, unsigned w, unsigned h)
{
	void *mem = NULL;
	if (!(path & GXC_GX2_PRESENT_OWN)) {
		GX2ColorBuffer probe;
		gxc_gx2_color_init(&probe, SCAN_FORMAT, w, h, GX2_TILE_MODE_DEFAULT, 1, NULL);
		if (whb->surface.image && probe.surface.imageSize <= whb->surface.imageSize &&
		    (uintptr_t)whb->surface.image % probe.surface.alignment == 0)
			mem = whb->surface.image;
	}
	if (s->t && s->cb.surface.width == w && s->cb.surface.height == h && (mem ? !s->own && s->cb.surface.image == mem : s->own))
		return 1;
	screen_release(s);
	if (mem) {
		gxc_gx2_color_init(&s->cb, SCAN_FORMAT, w, h, GX2_TILE_MODE_DEFAULT, 1, mem);
		s->t = gxc_tex_wrap_gx2(NULL, &s->cb);
		s->own = 0;
	} else {
		s->t = gxc_tex_create(w, h, GXC_RGBA8, GXC_TEX_TARGET);
		s->own = 1;
		if (s->t)
			s->cb = *gxc_tex_gx2_color(s->t);
	}
	return s->t != NULL;
}

static void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1)
{
	float *v = (float *)gxc_vtx_alloc(6 * 16);
	if (v) {
		const float q[24] = { x0, y0, u0, v0,  x1, y0, u1, v0,  x1, y1, u1, v1,
				      x0, y0, u0, v0,  x1, y1, u1, v1,  x0, y1, u0, v1 };
		memcpy(v, q, sizeof(q));
		gxc_draw_triangles(v, 6);
	}
}

static void draw(struct screen *s, gxc_tex *rt)
{
	float W = (float)s->cb.surface.width, H = (float)s->cb.surface.height, w, h, x0, y0;
	const float u[8] = { W, H, 0, 0, BORDER, BORDER, BORDER, 1.0f };
	gxc_set_target(s->t);
	gxc_blend(GXC_BLEND_NONE);
	if (!rt || !prog || (path & GXC_GX2_PRESENT_CLEAR))
		gxc_clear(BORDER, BORDER, BORDER, 1.0f);
	if (rt && prog) {
		struct gxc_present_rect r;
		gxc_present_fit(s->cb.surface.width, s->cb.surface.height, disp_w ? disp_w : gxc_tex_width(rt),
				disp_w ? disp_h : gxc_tex_height(rt), scale, &r);
		x0 = r.x;
		y0 = r.y;
		w = r.w;
		h = r.h;
		gxc_use(prog);
		if (scale == GXC_PRESENT_LINEAR)
			gxc_bind_tex_linear(0, rt);
		else
			gxc_bind_tex(0, rt);
		gxc_uniforms(u, sizeof(u));
		if (path & GXC_GX2_PRESENT_CLEAR)
			quad(x0, y0, x0 + w, y0 + h, 0, 0, 1, 1);
		else	/* the whole screen, uv extended linearly past the picture: the border where uv leaves [0, 1] */
			quad(0, 0, W, H, -x0 / w, -y0 / h, (W - x0) / w, (H - y0) / h);
	}
	/* the scan-buffer copy reads memory: flush the colour buffer */
	GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, s->cb.surface.image, s->cb.surface.imageSize);
}

/* ---- present ---- */
int gxc_present_pending(void)
{
	uint32_t swaps = 0, flips = 0;
	OSTime last_flip, last_vsync;
	if (!gxc_device_ready())
		return 0;
	GX2GetSwapStatus(&swaps, &flips, &last_flip, &last_vsync);
	return flips < swaps;
}

#ifdef GXC_NO_FRAME_TIMER	/* GXCORE_FRAME_TIMER=OFF (release builds): the marks compile out and timer.c is not linked */
#define gxc_frame_timer_mark(ft, stage) ((void)(ft), (void)(stage))
#endif
static struct gxc_frame_timer *mark_ft;
static unsigned mark_copy, mark_before, mark_after;

void gxc_present_marks(struct gxc_frame_timer *ft, unsigned before_copy, unsigned before_swap, unsigned after_swap)
{
	mark_ft = ft;
	mark_copy = before_copy;
	mark_before = before_swap;
	mark_after = after_swap;
}

static int present(gxc_tex *rt, int try_only)
{
	struct gxc_frame_timer *ft = mark_ft;
	gxc_gx_stats *st = gxc_internal_stats();
	gxc_internal_target keep;
	const GX2ColorBuffer *drc = WHBGfxGetDRCColourBuffer();
	struct screen *src[2];
	uint64_t t0 = gxc_now_us();
	int i, shared;
	mark_ft = NULL;
	if (!gxc_device_ready())
		return GXC_PRESENT_DONE;
	if (try_only && gxc_present_pending()) {	/* the previous frame is not on screen yet: drawing would wait */
		st->present_busy++;
		st->present_wait_us += gxc_now_us() - t0;
		return GXC_PRESENT_BUSY;
	}
	if (!prog) {
		static const char *const samplers[] = { "u_src", NULL };
		gxc_prog_desc d;
		memset(&d, 0, sizeof(d));
		d.name = "gxc_present";
		d.vs = gxc_shader_present_vs;
		d.fs = gxc_shader_present_fs;
		d.gsh = gxc_present_gsh;
		d.layout = GXC_VL_P2T2;
		d.samplers = samplers;
		prog = gxc_prog_create(&d);
	}
	gxc_internal_target_save(&keep);
	WHBGfxBeginRender();	/* waits for the previous swap (try: none is pending) */
	gxc_device_bind_context();
	tv_apply();
	shared = tv_w == drc->surface.width && tv_h == drc->surface.height;
	if (!screen_fit(&scr[1], drc, drc->surface.width, drc->surface.height) ||
	    (!shared && !screen_fit(&scr[0], WHBGfxGetTVColourBuffer(), tv_w, tv_h))) {
		gxc_log("gxc present: no screen target");
		gxc_internal_target_restore(&keep);
		return GXC_PRESENT_DONE;
	}
	src[0] = shared ? &scr[1] : &scr[0];
	src[1] = &scr[1];
	draw(src[0], rt);
	if (!shared)
		draw(src[1], rt);
	if (ft && mark_copy)
		gxc_frame_timer_mark(ft, mark_copy);
	for (i = 0; i < 2; i++) {
		GX2CopyColorBufferToScanBuffer(&src[i]->cb, i ? GX2_SCAN_TARGET_DRC : GX2_SCAN_TARGET_TV);
		shown[i] = src[i]->t;
	}
	/* WHBGfxFinishRender (SwapScanBuffers, Flush, DrawDone, TV / DRC enable), with the timer marks around the swap and
	   GX2DrawDone only when blocking */
	if (ft && mark_before)
		gxc_frame_timer_mark(ft, mark_before);
	GX2SwapScanBuffers();
	if (ft && mark_after)
		gxc_frame_timer_mark(ft, mark_after);
	GX2Flush();
	if (!try_only)
		GX2DrawDone();
	GX2SetTVEnable(TRUE);
	GX2SetDRCEnable(TRUE);
	gxc_device_bind_context();
	gxc_internal_target_restore(&keep);
	st->presents++;
	st->present_wait_us += gxc_now_us() - t0;
	return GXC_PRESENT_DONE;
}

int gxc_present(gxc_tex *rt) { return present(rt, 0); }
int gxc_present_try(gxc_tex *rt) { return present(rt, 1); }

void gxc_internal_present_shutdown(void)
{
	int i;
	if (prog)
		gxc_prog_destroy(prog);
	prog = NULL;
	for (i = 0; i < 2; i++) {
		screen_release(&scr[i]);
		shown[i] = NULL;
	}
}
