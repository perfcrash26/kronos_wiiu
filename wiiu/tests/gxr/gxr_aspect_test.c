/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxr present test: the picture's shape on the TV (1280 x 720) and the GamePad (854 x 480) for the Saturn's TV modes.
 *
 * The present fits a game picture at its display size (wiiu/video/gxr_present.c: gxr_display_size, gxr.h) through
 * gxcore's fit (gxc_present_fit, the rectangle gxcore's GX2 present draws). A hi-res picture (640 / 704 dots) is the
 * width of a 320 / 352-dot one on the TV, a double-density one (448 / 480 / 512 lines) the height of 224 / 240 / 256
 * lines: so 704 x 224 (the NiGHTS title screen) must show exactly as 352 x 224, 352 x 448 as 352 x 224, 704 x 480 as
 * 352 x 240. Before the fix the present fitted the texture's dot counts: 704 x 224 showed at ~3.1 : 1 (squished).
 *
 * Checks: the rule's display sizes, and the fit rectangle (x, y, w, h) of each mode on both screens, scaled (nearest /
 * linear) and integer, against hand-computed numbers. Argument "old" fits the dot counts instead (the present before
 * the fix): the hi-res and double-density checks must fail there (the test catches the bug).
 * "shot <in.ppm> <out.ppm> <screen w> <screen h> [old] [int]": a CPU copy of the present's picture (nearest, border
 * colour 16) for screenshots. Pure C, no GPU. Prints GXRT lines and "GXRT RESULT PASS|FAIL". */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gxcore/gx.h"
#include "gxr.h"
#include "gxr_gpu.h"

struct gxr_dbg gxr_dbg;	/* gxr_gpu.c's (gxr_present.c reads it; not linked here) */

static int old;

static void fit(unsigned sw, unsigned sh, unsigned w, unsigned h, enum gxc_present_scale s, struct gxc_present_rect *r)
{
	unsigned dw = w, dh = h;
	if (!old)
		gxr_display_size(w, h, &dw, &dh);
	gxc_present_fit(sw, sh, dw, dh, s, r);
}

static int near(float a, float b) { return fabsf(a - b) < 0.01f; }

int main(int argc, char **argv)
{
	/* the rule: (w, h) -> (display w, display h) */
	static const unsigned rule[][4] = {
		{ 320, 224, 320, 224 }, { 352, 224, 352, 224 }, { 320, 240, 320, 240 }, { 352, 256, 352, 256 },
		{ 640, 224, 320, 224 }, { 704, 224, 352, 224 }, { 704, 240, 352, 240 }, { 320, 448, 320, 224 },
		{ 352, 448, 352, 224 }, { 352, 480, 352, 240 }, { 704, 480, 352, 240 }, { 704, 512, 352, 256 },
		{ 640, 480, 320, 240 },
	};
	/* the fit: picture w, h; screen w, h; integer; expected x, y, w, h (hand-computed from the normal mode) */
	static const struct { unsigned w, h, sw, sh, integer; float x, y, rw, rh; } cases[] = {
		/* TV 1280 x 720, scaled: 320 x 224 -> 1028.57 x 720; 352 x 224 -> 1131.43 x 720; 352 x 240 -> 1056 x 720 */
		{ 320, 224, 1280, 720, 0, 125, 0, 1028.571f, 720 },
		{ 352, 224, 1280, 720, 0, 74, 0, 1131.429f, 720 },
		{ 704, 224, 1280, 720, 0, 74, 0, 1131.429f, 720 },
		{ 640, 224, 1280, 720, 0, 125, 0, 1028.571f, 720 },
		{ 352, 448, 1280, 720, 0, 74, 0, 1131.429f, 720 },
		{ 704, 480, 1280, 720, 0, 112, 0, 1056, 720 },
		/* GamePad 854 x 480, scaled: 685.71 / 754.29 / 704 x 480 */
		{ 320, 224, 854, 480, 0, 84, 0, 685.714f, 480 },
		{ 352, 224, 854, 480, 0, 49, 0, 754.286f, 480 },
		{ 704, 224, 854, 480, 0, 49, 0, 754.286f, 480 },
		{ 640, 224, 854, 480, 0, 84, 0, 685.714f, 480 },
		{ 352, 448, 854, 480, 0, 49, 0, 754.286f, 480 },
		{ 704, 480, 854, 480, 0, 75, 0, 704, 480 },
		/* integer: TV x3 (960 x 672, 1056 x 672, 1056 x 720), GamePad x2 (640 x 448, 704 x 448, 704 x 480) */
		{ 320, 224, 1280, 720, 1, 160, 24, 960, 672 },
		{ 352, 224, 1280, 720, 1, 112, 24, 1056, 672 },
		{ 704, 224, 1280, 720, 1, 112, 24, 1056, 672 },
		{ 640, 224, 1280, 720, 1, 160, 24, 960, 672 },
		{ 352, 448, 1280, 720, 1, 112, 24, 1056, 672 },
		{ 704, 480, 1280, 720, 1, 112, 0, 1056, 720 },
		{ 320, 224, 854, 480, 1, 107, 16, 640, 448 },
		{ 352, 224, 854, 480, 1, 75, 16, 704, 448 },
		{ 704, 224, 854, 480, 1, 75, 16, 704, 448 },
		{ 640, 224, 854, 480, 1, 107, 16, 640, 448 },
		{ 352, 448, 854, 480, 1, 75, 16, 704, 448 },
		{ 704, 480, 854, 480, 1, 75, 0, 704, 480 },
	};
	unsigned i, bad = 0, n = 0, bad_normal = 0;
	struct gxc_present_rect r;

	if (argc >= 6 && !strcmp(argv[1], "shot")) {	/* a CPU copy of the present's screen */
		unsigned pw, ph, mx, W = (unsigned)atoi(argv[4]), H = (unsigned)atoi(argv[5]), x, y;
		int a, integer = 0;
		unsigned char *in, *out;
		FILE *f = fopen(argv[2], "rb");
		for (a = 6; a < argc; a++) {
			old |= !strcmp(argv[a], "old");
			integer |= !strcmp(argv[a], "int");
		}
		if (!f || fscanf(f, "P6 %u %u %u", &pw, &ph, &mx) != 3 || fgetc(f) == EOF)
			return 2;
		in = malloc((size_t)pw * ph * 3);
		out = malloc((size_t)W * H * 3);
		if (!in || !out || fread(in, 3, (size_t)pw * ph, f) != (size_t)pw * ph)
			return 2;
		fclose(f);
		fit(W, H, pw, ph, integer ? GXC_PRESENT_INTEGER : GXC_PRESENT_NEAREST, &r);
		for (y = 0; y < H; y++)
			for (x = 0; x < W; x++) {
				float u = (x + 0.5f - r.x) / r.w, v = (y + 0.5f - r.y) / r.h;
				unsigned char *o = out + ((size_t)y * W + x) * 3;
				if (u < 0 || u >= 1 || v < 0 || v >= 1)
					o[0] = o[1] = o[2] = 16;
				else
					memcpy(o, in + ((size_t)(unsigned)(v * ph) * pw + (unsigned)(u * pw)) * 3, 3);
			}
		if (!(f = fopen(argv[3], "wb")))
			return 2;
		fprintf(f, "P6\n%u %u\n255\n", W, H);
		fwrite(out, 3, (size_t)W * H, f);
		fclose(f);
		printf("GXRT shot %ux%u on %ux%u%s%s: x=%.0f y=%.0f w=%.2f h=%.2f -> %s\n", pw, ph, W, H, old ? " old" : "",
		       integer ? " int" : "", r.x, r.y, r.w, r.h, argv[3]);
		return 0;
	}
	old = argc > 1 && !strcmp(argv[1], "old");

	for (i = 0; i < sizeof(rule) / sizeof(rule[0]); i++) {
		unsigned dw = 0, dh = 0;
		gxr_display_size(rule[i][0], rule[i][1], &dw, &dh);
		n++;
		if (dw != rule[i][2] || dh != rule[i][3]) {
			bad++;
			printf("GXRT rule FAIL %ux%u -> %ux%u, want %ux%u\n", rule[i][0], rule[i][1], dw, dh, rule[i][2], rule[i][3]);
		}
	}
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		int ok, normal = cases[i].w < 640 && cases[i].h < 400;
		fit(cases[i].sw, cases[i].sh, cases[i].w, cases[i].h, cases[i].integer ? GXC_PRESENT_INTEGER : GXC_PRESENT_LINEAR, &r);
		ok = near(r.x, cases[i].x) && near(r.y, cases[i].y) && near(r.w, cases[i].rw) && near(r.h, cases[i].rh);
		n++;
		printf("GXRT fit %3ux%-3u on %4ux%-3u %s x=%4.0f y=%3.0f w=%8.3f h=%7.3f shape=%.3f %s\n", cases[i].w, cases[i].h,
		       cases[i].sw, cases[i].sh, cases[i].integer ? "int   " : "scaled", r.x, r.y, r.w, r.h, r.w / r.h,
		       ok ? "ok" : "FAIL");
		if (!ok) {
			bad++;
			bad_normal += normal;
			printf("GXRT   want x=%.0f y=%.0f w=%.3f h=%.3f\n", cases[i].x, cases[i].y, cases[i].rw, cases[i].rh);
		}
	}
	if (old) {	/* the fit by dot counts: the rule's checks pass, the normal modes fit the same, the others must fail */
		printf("GXRT old fit: %u of %u checks fail (hi-res / double-density), normal modes failing %u\n", bad, n, bad_normal);
		printf("GXRT RESULT %s (old fit: the bug must show)\n", bad && !bad_normal ? "PASS" : "FAIL");
		return bad && !bad_normal ? 0 : 1;
	}
	printf("GXRT aspect: %u of %u checks fail\n", bad, n);
	printf("GXRT RESULT %s (display shape expected)\n", bad ? "FAIL" : "PASS");
	return bad ? 1 : 0;
}
