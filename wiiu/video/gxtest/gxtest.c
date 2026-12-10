/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gxtest: one fixed scene through the gx layer (../gx/gx.h), the same source for both back-ends (
 * the renderer's first test):
 *   clear; a quad textured from an R8 texture whose bytes are decoded to colour in the shader with float bit-field
 *   arithmetic; a uniform-block coloured quad; an alpha-blended quad (vertex colour); a copy of a rectangle of the
 *   target into a texture by a draw, sampled back with texelFetch(gl_FragCoord) and a channel swizzle;
 *   then read-back, a 64-bit FNV-1a hash of the RGBA bytes, a PPM, and (GX2) a few seconds on the screen.
 * x86: gxtest_gl <out.ppm>   (EGL surfaceless, GL 4.5 core, Mesa llvmpipe)
 * Wii U: gxtest.rpx/.wuhb: log lines "GXTEST ..." (Cafe log / UDP 4405), PPM to sd:/wiiu/kronos_gxtest/gx2.ppm,
 *   picture on TV + GamePad, "CEMU_RUN_DONE" for the Cemu runner, then back to the Wii U Menu. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gx.h"

#define RT_W 320
#define RT_H 224

#ifdef __WIIU__
#include "log_wiiu.h"
#define LOG(...) blog(__VA_ARGS__)
#else
#define LOG(...) (printf(__VA_ARGS__), printf("\n"), fflush(stdout))
#endif

/* ---- shaders (no #version: gx adds its prelude) ---- */
static const char vs_pos_uv[] =
	"layout(location = 0) in vec2 a_pos;\n"
	"layout(location = 1) in vec2 a_uv;\n"
	"layout(std140, binding = 0) uniform gx_ublock { vec4 u_size; vec4 u_color; vec4 u_off; };\n"
	"out vec2 v_uv;\n"
	"void main() { v_uv = a_uv; gl_Position = gx_position(a_pos, u_size.xy); }\n";

/* R8 texel -> byte b; low nibble -> red, high nibble -> green, bit 3 -> blue */
static const char fs_r8_decode[] =
	"in vec2 v_uv;\n"
	"layout(binding = 0) uniform sampler2D u_tex;\n"
	"layout(location = 0) out vec4 o_color;\n"
	"void main() {\n"
	"    float b = gx_byte(texture(u_tex, v_uv).r);\n"
	"    float lo = gx_bits(b, 0.0, 4.0), hi = gx_bits(b, 4.0, 4.0);\n"
	"    o_color = vec4(lo * 17.0 / 255.0, hi * 17.0 / 255.0, gx_bit(b, 3.0), 1.0);\n"
	"}\n";

static const char vs_pos[] =
	"layout(location = 0) in vec2 a_pos;\n"
	"layout(std140, binding = 0) uniform gx_ublock { vec4 u_size; vec4 u_color; vec4 u_off; };\n"
	"void main() { gl_Position = gx_position(a_pos, u_size.xy); }\n";

static const char fs_uniform[] =
	"layout(std140, binding = 0) uniform gx_ublock { vec4 u_size; vec4 u_color; vec4 u_off; };\n"
	"layout(location = 0) out vec4 o_color;\n"
	"void main() { o_color = u_color; }\n";

static const char vs_pos_uv_col[] =
	"layout(location = 0) in vec2 a_pos;\n"
	"layout(location = 1) in vec2 a_uv;\n"
	"layout(location = 2) in vec4 a_col;\n"
	"layout(std140, binding = 0) uniform gx_ublock { vec4 u_size; vec4 u_color; vec4 u_off; };\n"
	"out vec4 v_col;\n"
	"void main() { v_col = a_col; gl_Position = gx_position(a_pos, u_size.xy); }\n";

static const char fs_vcol[] =
	"in vec4 v_col;\n"
	"layout(location = 0) out vec4 o_color;\n"
	"void main() { o_color = v_col; }\n";

/* the copied rectangle, read at gl_FragCoord - u_off with a channel swizzle (exact: no arithmetic on the colour) */
static const char fs_fetch[] =
	"layout(std140, binding = 0) uniform gx_ublock { vec4 u_size; vec4 u_color; vec4 u_off; };\n"
	"layout(binding = 0) uniform sampler2D u_tex;\n"
	"layout(location = 0) out vec4 o_color;\n"
	"void main() { o_color = texelFetch(u_tex, ivec2(floor(gl_FragCoord.xy) - u_off.xy), 0).gbra; }\n";

static void quad(float *v, unsigned stride_f, float x0, float y0, float x1, float y1)
{
	static const int c[6][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 0 }, { 1, 1 }, { 0, 1 } };
	unsigned i;
	for (i = 0; i < 6; i++) {
		float *p = v + i * stride_f;
		p[0] = c[i][0] ? x1 : x0;
		p[1] = c[i][1] ? y1 : y0;
		if (stride_f >= 4) {
			p[2] = (float)c[i][0];
			p[3] = (float)c[i][1];
		}
	}
}

static void ublock(float r, float g, float b, float a, float ox, float oy)
{
	float u[12] = { RT_W, RT_H, 0, 0, r, g, b, a, ox, oy, 0, 0 };
	gx_uniforms(u, sizeof(u));
}

static uint64_t fnv64(const uint8_t *p, size_t n)
{
	uint64_t h = 0xcbf29ce484222325ull;
	while (n--) {
		h ^= *p++;
		h *= 0x100000001b3ull;
	}
	return h;
}

static uint8_t pixels[RT_W * RT_H * 4];
static gx_tex *rt;

/* builds the scene into rt; returns 0 on failure */
static int scene(void)
{
	static const char *const s_tex[] = { "u_tex", NULL };
	static uint8_t r8[32 * 32];
	gx_prog *p_r8, *p_uni, *p_vcol, *p_fetch;
	gx_tex *tex_r8, *fbcopy;
	float *v;
	unsigned x, y, i;

	p_r8 = gx_prog_create("r8_decode", vs_pos_uv, fs_r8_decode, GX_VL_P2T2, s_tex);
	p_uni = gx_prog_create("uniform", vs_pos, fs_uniform, GX_VL_P2, NULL);
	p_vcol = gx_prog_create("vcol", vs_pos_uv_col, fs_vcol, GX_VL_P2T2C4, NULL);
	p_fetch = gx_prog_create("fetch", vs_pos_uv, fs_fetch, GX_VL_P2T2, s_tex);
	if (!p_r8 || !p_uni || !p_vcol || !p_fetch || !gx_common_copy_prog())
		return 0;
	LOG("GXTEST hashes r8 %016llx uni %016llx vcol %016llx fetch %016llx copy %016llx",
	    (unsigned long long)gx_prog_hash(p_r8), (unsigned long long)gx_prog_hash(p_uni),
	    (unsigned long long)gx_prog_hash(p_vcol), (unsigned long long)gx_prog_hash(p_fetch),
	    (unsigned long long)gx_prog_hash(gx_common_copy_prog()));

	rt = gx_tex_create(RT_W, RT_H, GX_RGBA8, GX_TEX_TARGET);
	fbcopy = gx_tex_create(96, 96, GX_RGBA8, GX_TEX_TARGET);
	tex_r8 = gx_tex_create(32, 32, GX_R8, 0);
	if (!rt || !fbcopy || !tex_r8)
		return 0;
	for (y = 0; y < 32; y++)
		for (x = 0; x < 32; x++)
			r8[y * 32 + x] = (uint8_t)(x * 8 + y * 3 + ((x ^ y) & 4) * 16);
	gx_tex_upload(tex_r8, 0, 0, 32, 32, r8, 32);

	/* 1. clear */
	gx_set_target(rt);
	gx_clear(32 / 255.0f, 48 / 255.0f, 96 / 255.0f, 1.0f);
	gx_blend(GX_BLEND_NONE);

	/* 2. R8 decode quad (128x128 px, 4 px per texel; texel centres never fall on a boundary) */
	gx_use(p_r8);
	gx_bind_tex(0, tex_r8);
	ublock(0, 0, 0, 0, 0, 0);
	v = gx_vtx_alloc(6 * 16);
	quad(v, 4, 16, 16, 144, 144);
	gx_draw_triangles(v, 6);

	/* 3. uniform-block colour */
	gx_use(p_uni);
	ublock(200 / 255.0f, 40 / 255.0f, 40 / 255.0f, 1.0f, 0, 0);
	v = gx_vtx_alloc(6 * 8);
	quad(v, 2, 176, 16, 304, 80);
	gx_draw_triangles(v, 6);

	/* 4. alpha-blended quad, colour from the vertices (constant over the quad) */
	gx_use(p_vcol);
	gx_blend(GX_BLEND_ALPHA);
	ublock(0, 0, 0, 0, 0, 0);
	v = gx_vtx_alloc(6 * 32);
	quad(v, 8, 96, 96, 224, 176);
	for (i = 0; i < 6; i++) {
		v[i * 8 + 4] = 40 / 255.0f;
		v[i * 8 + 5] = 220 / 255.0f;
		v[i * 8 + 6] = 80 / 255.0f;
		v[i * 8 + 7] = 128 / 255.0f;
	}
	gx_draw_triangles(v, 6);
	gx_blend(GX_BLEND_NONE);

	/* 5. copy rt (80,80)-(176,176) into fbcopy by a draw, then sample it into rt at (208,112) */
	gx_copy_rect(fbcopy, 0, 0, rt, 80, 80, 96, 96);
	gx_set_target(rt);
	gx_blend(GX_BLEND_NONE);
	gx_use(p_fetch);
	gx_bind_tex(0, fbcopy);
	ublock(0, 0, 0, 0, 208, 112);
	v = gx_vtx_alloc(6 * 16);
	quad(v, 4, 208, 112, 304, 208);
	gx_draw_triangles(v, 6);
	return 1;
}

static void report(const char *backend)
{
	static const int probe[][2] = { { 2, 2 }, { 20, 20 }, { 140, 20 }, { 200, 40 }, { 120, 120 },
					{ 200, 150 }, { 210, 114 }, { 300, 200 }, { 100, 170 } };
	unsigned i;
	LOG("GXTEST RESULT backend=%s %dx%d hash=%016llx", backend, RT_W, RT_H,
	    (unsigned long long)fnv64(pixels, sizeof(pixels)));
	for (i = 0; i < sizeof(probe) / sizeof(probe[0]); i++) {
		const uint8_t *p = pixels + (probe[i][1] * RT_W + probe[i][0]) * 4;
		LOG("GXTEST px %d,%d = %02x%02x%02x%02x", probe[i][0], probe[i][1], p[0], p[1], p[2], p[3]);
	}
}

static int write_ppm(const char *path)
{
	FILE *f = fopen(path, "wb");
	unsigned i;
	if (!f)
		return 0;
	fprintf(f, "P6\n%d %d\n255\n", RT_W, RT_H);
	for (i = 0; i < RT_W * RT_H; i++)
		fwrite(pixels + i * 4, 1, 3, f);
	fclose(f);
	return 1;
}

static void gx_log_line(const char *line)
{
	LOG("%s", line);
}

#ifndef __WIIU__
/* ---------------- x86: EGL surfaceless + GL 4.5 core ---------------- */
#include <EGL/egl.h>
#include <EGL/eglext.h>

static int egl_up(void)
{
	PFNEGLGETPLATFORMDISPLAYEXTPROC gpd =
		(PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
	static const EGLint cattr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
					EGL_NONE };
	static const EGLint xattr[] = { EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 5,
					EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
	EGLDisplay dpy = gpd ? gpd(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL) : EGL_NO_DISPLAY;
	EGLint maj, min, n;
	EGLConfig cfg;
	EGLContext ctx;
	if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &maj, &min) || !eglBindAPI(EGL_OPENGL_API) ||
	    !eglChooseConfig(dpy, cattr, &cfg, 1, &n) || n < 1)
		return 0;
	ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, xattr);
	return ctx != EGL_NO_CONTEXT && eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx);
}

int main(int argc, char **argv)
{
	const char *out = argc > 1 ? argv[1] : "gxtest.ppm";
	gx_set_log(gx_log_line);
	if (!egl_up()) {
		LOG("GXTEST ERROR EGL");
		return 1;
	}
	if (!gx_init() || !scene()) {
		LOG("GXTEST ERROR init/scene");
		return 1;
	}
	if (!gx_readback(rt, pixels, RT_W * 4)) {
		LOG("GXTEST ERROR readback");
		return 1;
	}
	report(gx_backend_name());
	if (!write_ppm(out))
		LOG("GXTEST ERROR ppm %s", out);
	gx_present(rt);
	gx_shutdown();
	return 0;
}

#else
/* ---------------- Wii U: GX2 on its own core-0 thread with a big stack (CafeGLSL recurses deeply) ---------------- */
#include <malloc.h>
#include <sys/stat.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <sysapp/launch.h>
#include <whb/proc.h>

#define SD_DIR "fs:/vol/external01/wiiu/kronos_gxtest"
static OSThread thr;
static volatile int thr_done, may_exit;

static void present_for(int ms)
{
	OSTime t0 = OSGetSystemTime(), end = t0 + OSMillisecondsToTicks(ms);
	unsigned n = 0;
	while (OSGetSystemTime() < end) {
		gx_present(rt);
		n++;
	}
	LOG("GXTEST presented %u frames in %u ms", n, (unsigned)OSTicksToMilliseconds(OSGetSystemTime() - t0));
}

static int gx_thread(int argc, const char **argv)
{
	int ok;
	OSTime t0;
	(void)argc;
	(void)argv;
	gx_set_log(gx_log_line);
	t0 = OSGetSystemTime();
	ok = gx_init();
	LOG("GXTEST gx_init %s", ok ? "ok" : "FAILED");
	if (ok) {
		ok = scene();
		LOG("GXTEST scene %s in %u ms", ok ? "ok" : "FAILED",
		    (unsigned)OSTicksToMilliseconds(OSGetSystemTime() - t0));
	}
	if (ok) {
		t0 = OSGetSystemTime();
		ok = gx_readback(rt, pixels, RT_W * 4);
		LOG("GXTEST readback %s in %u us", ok ? "ok" : "FAILED",
		    (unsigned)OSTicksToMicroseconds(OSGetSystemTime() - t0));
	}
	if (ok) {
		report(gx_backend_name());
		mkdir(SD_DIR, 0777);
		LOG("GXTEST ppm %s", write_ppm(SD_DIR "/gx2.ppm") ? "written" : "FAILED");
		present_for(3000);
	}
	LOG("CEMU_RUN_DONE");
	if (ok)
		present_for(3000);
	thr_done = 1;
	while (!may_exit)
		OSSleepTicks(OSMillisecondsToTicks(10));
	gx_shutdown();
	thr_done = 2;
	return 0;
}

int main(void)
{
	static uint8_t *stack;
	const unsigned stack_size = 4 << 20;
	int k;
	WHBProcInit();
	log_wiiu_open();
	log_wiiu_net(3000);
	LOG("GXTEST start");
	stack = memalign(16, stack_size);
	if (stack && OSCreateThread(&thr, gx_thread, 0, NULL, stack + stack_size, stack_size, 16,
				    OS_THREAD_ATTRIB_AFFINITY_CPU0)) {
		OSSetThreadName(&thr, "gxtest GX2");
		OSResumeThread(&thr);
		while (WHBProcIsRunning() && !thr_done)
			OSSleepTicks(OSMillisecondsToTicks(50));
	} else {
		LOG("GXTEST ERROR thread");
		thr_done = 2;
	}
	/* hold the log lines on the wire, then back to the Wii U Menu through ProcUI */
	for (k = 0; k < 20 && WHBProcIsRunning(); k++)
		OSSleepTicks(OSMillisecondsToTicks(100));
	SYSLaunchMenu();
	while (WHBProcIsRunning())
		OSSleepTicks(OSMillisecondsToTicks(100));
	may_exit = 1;
	for (k = 0; k < 300 && thr_done != 2; k++)
		OSSleepTicks(OSMillisecondsToTicks(10));
	log_wiiu_close();
	WHBProcShutdown();
	return 0;
}
#endif
