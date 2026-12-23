/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr render test: NBG0 bitmap with line scroll (the NiGHTS intro movie's set-up, made up here: no game data).
 *
 * The scene: 352 x 224, NBG0 a 512 x 256 RGB24 bitmap; picture lines of 352 dots packed back to back in the bitmap, so
 * most of them start in one bitmap row and run on into the next; the line scroll table (H and V per line) points
 * each screen line at its picture line, with a horizontal scroll of -16 (2032) as the game sets it. Every dot of the
 * bitmap holds its own linear index, so a picture dot says where it was read from.
 * Expected (Kronos-GL Vdp2DrawBitmapLineScroll, the hardware): screen dot (x, l) = bitmap dot l * 352 + x. The old real
 * path wrapped each line inside its bitmap row (horizontal lines from elsewhere: the intro "missing lines").
 *
 * Checks: the real picture (model=0) and the Kronos-GL model picture (model=1) both equal the expectation, every dot.
 * With the switch off (gxr_bench_bitmap_ls(0), or run against a gxr_vdp2.c before the switch existed) the real picture
 * must differ: argument "old" expects the old wrap (the test reproduces the bug).
 * x86 only (gxcore's GL twin under Mesa): wiiu/tests/gxr/gxr-test.sh. Prints GXRT lines and "GXRT RESULT PASS|FAIL". */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gxr_int.h"
#include "gxr_gpu.h"
#include "vdp_rec.h"

/* what gxr_replay.c (the render loop, not linked here) owns */
uint8_t gxr_vram[0x100000];
Vdp2 gxr_lines[270];
int32_t gxr_cram_line[270];
uint32_t gxr_n_lines, gxr_frame_pal;
uint8_t gxr_cram[GXR_CRAM_ROWS][4096];
uint32_t gxr_vdp1_tvmr;
int gxr_cram_live_dirty;
int gxr_gpu_up;
extern int gxr_bmp_ls_linear __attribute__((weak));	/* absent before the fix: the old path */

void gxr_log(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

uint64_t vrec_ticks(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

double vrec_ticks_us(uint64_t t)
{
	return (double)t / 1000.0;
}

#define W 352
#define H 224
#define BW 512
#define BH 256
#define BASE 0u		/* MPOFN = 0: the 315 KB of picture lines stay inside VDP2 RAM */
#define TBL 0x7E000u	/* line scroll table (LSTA0 = TBL / 2), after the bitmap dots used */
#define SCX 2032	/* -16 in 11 bits */

static void put16(uint32_t a, unsigned v)
{
	gxr_vram[a] = (uint8_t)(v >> 8);
	gxr_vram[a + 1] = (uint8_t)v;
}

/* the bitmap dot k as RGB24 (bytes: 0x80 | -, B, G, R in Saturn order; the layer reads R = byte 3, G = 2, B = 1) */
static void dot_rgb(unsigned k, uint8_t *rgb)
{
	rgb[0] = (uint8_t)k;
	rgb[1] = (uint8_t)(k >> 8);
	rgb[2] = (uint8_t)(0x40 + (k >> 16) * 0x30);
}

static void scene(void)
{
	unsigned k, l;
	Vdp2 r;
	memset(gxr_vram, 0, sizeof(gxr_vram));
	for (k = 0; k < TBL / 4; k++) {
		uint8_t c[3];
		dot_rgb(k, c);
		gxr_vram[BASE + 4 * k + 0] = 0x80;
		gxr_vram[BASE + 4 * k + 1] = c[2];
		gxr_vram[BASE + 4 * k + 2] = c[1];
		gxr_vram[BASE + 4 * k + 3] = c[0];
	}
	/* entry l (8 bytes: H int, H frac, V int, V frac): picture line l starts at bitmap dot l * 352 + 16 (the scroll
	   takes 16 back) */
	for (l = 0; l < H; l++) {
		unsigned p = l * W + 16;
		put16(TBL + 8 * l, p % BW);
		put16(TBL + 8 * l + 2, 0);
		put16(TBL + 8 * l + 4, p / BW);
		put16(TBL + 8 * l + 6, 0);
	}
	memset(&r, 0, sizeof(r));
	r.TVMD = 0x8101;	/* display on, back-screen border, 352 x 224, not interlaced */
	r.BGON = 0x0101;	/* NBG0, transparency off */
	r.CHCTLA = 0x0042;	/* NBG0 bitmap 512 x 256, 16M colours */
	r.MPOFN = 0x0000;
	r.PRINA = 7;
	r.SCRCTL = 0x0006;	/* NBG0 line scroll X and Y, every line */
	r.LSTA0.all = TBL >> 1;
	r.SCXIN0 = SCX;
	r.ZMXN0.all = r.ZMYN0.all = 0x10000;
	r.CYCA0L = r.CYCA0U = r.CYCA1L = r.CYCA1U = 0x4444;	/* NBG0 character reads in every bank */
	r.CYCB0L = r.CYCB0U = r.CYCB1L = r.CYCB1U = 0x4444;
	for (l = 0; l < 270; l++) {
		gxr_lines[l] = r;
		gxr_cram_line[l] = 0;
	}
	gxr_n_lines = H;
	gxr_frame_pal = 0;
	gxr_vdp1_tvmr = 0;
}

/* screen dot (x, l): expected bitmap dot (new = read on linearly; old = wrapped inside the row) */
static unsigned want(unsigned x, unsigned l, int old)
{
	unsigned p = l * W + 16, h = p % BW, v = p / BW;
	unsigned sh = (h + SCX) & (BW - 1), sv = v;
	if (old)	/* the row of the entry, the dot wrapped inside it */
		return v * BW + ((sh + x) & (BW - 1));
	if (h < sh && sv > 0)	/* the start wrapped: one row up (Kronos-GL) */
		sv--;
	return sv * BW + sh + x;
}

static unsigned check(const uint8_t *pix, int old, const char *what, int tol)
{
	unsigned x, l, bad = 0, first = 0, fg = 0, fw = 0;
	for (l = 0; l < H; l++)
		for (x = 0; x < W; x++) {
			uint8_t c[3];
			const uint8_t *p = pix + 4 * (l * W + x);
			dot_rgb(want(x, l, old), c);
			if (abs(p[0] - c[0]) > tol || abs(p[1] - c[1]) > tol || abs(p[2] - c[2]) > tol) {
				if (!bad++)
					first = l * W + x, fg = (unsigned)p[0] << 16 | p[1] << 8 | p[2], fw = (unsigned)c[0] << 16 | c[1] << 8 | c[2];
			}
		}
	printf("GXRT %s: %u of %u dots differ from the %s expectation%s", what, bad, W * H, old ? "old (wrap)" : "linear",
	       bad ? "" : "\n");
	if (bad)
		printf(" (first at x=%u line=%u: %06x, want %06x)\n", first % W, first / W, fg, fw);
	return bad;
}

int main(int argc, char **argv)
{
	int old = argc > 1 && !strcmp(argv[1], "old");
	static uint8_t pix[W * H * 4];
	unsigned p, bad = 0;
	struct gxr_frame_info fi;
	gxc_tex *out;
	if (&gxr_bmp_ls_linear)
		gxr_bmp_ls_linear = !old;
	else if (!old)
		printf("GXRT note: no gxr_bmp_ls_linear (a renderer before the fix): the old path\n");
	if (!gxr_gpu_init() || !gxr_vdp2_init() || !gxr_vdp1_init()) {
		printf("GXRT RESULT FAIL (GPU set-up)\n");
		return 2;
	}
	gxr_gpu_up = 1;
	scene();
	for (p = 0; p < 128; p++)
		gxr_vdp2_vram_page(p, gxr_vram + p * 4096);
	memset(gxr_cram, 0, sizeof(gxr_cram));
	gxr_vdp2_cram_version(0, gxr_cram[0]);
	gxr_vdp2_cram_version(GXR_CRAM_LIVE, gxr_cram[GXR_CRAM_LIVE]);
	out = gxc_tex_create(W, H, GXC_RGBA8, GXC_TEX_TARGET);
	if (!out) {
		printf("GXRT RESULT FAIL (target)\n");
		return 2;
	}
	/* the real picture */
	memset(&fi, 0, sizeof(fi));
	gxr_vdp2_compose(out, W, H, 1, 1, 0, gxr_vdp1_fb(0), &fi);
	if (!gxc_readback(out, pix, W * 4)) {
		printf("GXRT RESULT FAIL (read-back)\n");
		return 2;
	}
	printf("GXRT real picture: layers=%x feat=%06x other=%04x\n", (unsigned)fi.layers, (unsigned)fi.feat,
	       (unsigned)fi.other);
	bad += check(pix, old, old ? "real picture, switch off" : "real picture", 0) != 0;
	if (!(fi.layers & 1) || !(fi.feat & GXR_F_LSCR)) {
		printf("GXRT the scene did not draw NBG0 with line scroll\n");
		bad++;
	}
	/* the Kronos-GL model picture: always the linear read */
	memset(&fi, 0, sizeof(fi));
	gxr_vdp2_compose(out, W, H, 1, 1, 1, gxr_vdp1_fb(0), &fi);
	if (!gxc_readback(out, pix, W * 4)) {
		printf("GXRT RESULT FAIL (read-back)\n");
		return 2;
	}
	bad += check(pix, 0, "Kronos-GL model picture (its normalised-float colours: +-2)", 2) != 0;
	printf("GXRT RESULT %s (%s)\n", bad ? "FAIL" : "PASS", old ? "old path expected" : "linear expected");
	return bad ? 1 : 0;
}
