/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gx: the parts both back-ends share (see gx.h): the GLSL prelude, logging, source hashing, vertex layouts, and the
 * copy-rectangle draw, written on the public API so the GX2 and GL back-ends run the same draw sequence. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gx.h"

/* ---- GLSL prelude ----
 * Same text on both back-ends except GX_Y_SIGN (the viewport's y direction; see gx.h). CafeGLSL takes
 * "#version 430 core" like the Citra GX2 renderer (gx2_util.h GLSL_PREAMBLE there); Mesa's GL 4.5 core takes it too.
 * The bit-field helpers are the design's float decode rule (section 4): bytes from UNORM texels by
 * floor(t * 255 + 0.5), fields by floor(x / 2^n) and mod(x, 2^m); exact while values stay below 2^24. */
#define GX_PRELUDE_COMMON \
	"precision highp float;\n" \
	"vec4 gx_position(vec2 p, vec2 size) {\n" \
	"    vec2 n = p / size * 2.0 - 1.0;\n" \
	"    return vec4(n.x, n.y * GX_Y_SIGN, 0.0, 1.0);\n" \
	"}\n" \
	"float gx_byte(float t) { return floor(t * 255.0 + 0.5); }\n" \
	"float gx_bits(float x, float shift, float count) {\n" \
	"    return mod(floor(x / exp2(shift)), exp2(count));\n" \
	"}\n" \
	"float gx_bit(float x, float n) { return mod(floor(x / exp2(n)), 2.0); }\n"

/* gx_div(a, b): every division whose rounding could matter goes through it, so the x86 mirror can run them as Latte
   does (KRONOS_GX_LATTE, below); the shaders must not depend on how it rounds */
#define GX_DIV_EXACT "#define gx_div(a, b) ((a) / (b))\n"

#if defined(GX_BACKEND_GX2)
/* GX2SetViewport maps NDC y = +1 to the first memory row of the viewport (the Citra Wii U port's gx2_texture_runtime.cpp DrawQuad) */
static const char prelude[] = "#version 430 core\n#define GX_GX2 1\n#define GX_Y_SIGN (-1.0)\n" GX_PRELUDE_COMMON GX_DIV_EXACT;
#else
/* GL: window y = 0 (NDC y = -1) is FBO row 0, which is texture row 0 and glReadPixels row 0 */
static const char prelude[] = "#version 430 core\n#define GX_GL 1\n#define GX_Y_SIGN (1.0)\n" GX_PRELUDE_COMMON GX_DIV_EXACT;
/* KRONOS_GX_LATTE=1 (x86 mirror test mode): divisions as Latte does them, a multiply by a reciprocal, here off by one
   ulp (=1 towards zero, =2 away from it; worse than RECIP_IEEE, exact for powers of two) to expose every result that depends on the
   rounding of a division */
#define GX_LATTE_PRELUDE(OP) "#version 430 core\n#define GX_GL 1\n#define GX_LATTE_DIV 1\n#define GX_Y_SIGN (1.0)\n" \
	GX_PRELUDE_COMMON \
	"float gx_rcp(float b) {\n" \
	"    float r = 1.0 / b;\n" \
	"    return (floatBitsToUint(b) & 0x7FFFFFu) == 0u ? r : uintBitsToFloat(floatBitsToUint(r) " OP " 1u);\n" \
	"}\n" \
	"float gx_div(float a, float b) { return a * gx_rcp(b); }\n" \
	"vec2 gx_div(vec2 a, float b) { return a * gx_rcp(b); }\n" \
	"vec3 gx_div(vec3 a, float b) { return a * gx_rcp(b); }\n"
static const char prelude_latte[] = GX_LATTE_PRELUDE("-");
static const char prelude_latte_up[] = GX_LATTE_PRELUDE("+");
#endif

const char *gx_prelude(void)
{
#if !defined(GX_BACKEND_GX2)
	static int latte = -1;
	if (latte < 0) {
		const char *e = getenv("KRONOS_GX_LATTE");
		latte = e && (*e == '1' || *e == '2') ? *e - '0' : 0;
		if (latte)
			gx_log("gx: KRONOS_GX_LATTE=%d, Latte-like divisions (reciprocal one ulp %s) in every program", latte, latte == 1 ? "down" : "up");
	}
	if (latte)
		return latte == 1 ? prelude_latte : prelude_latte_up;
#endif
	return prelude;
}

/* ---- log ---- */
static void log_stderr(const char *line)
{
	fprintf(stderr, "%s\n", line);
}
static void (*log_fn)(const char *) = log_stderr;

void gx_set_log(void (*fn)(const char *line))
{
	log_fn = fn ? fn : log_stderr;
}

void gx_log(const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	log_fn(buf);
}

/* ---- source hash (shader cache key) ---- */
static uint64_t fnv(uint64_t h, const char *s)
{
	while (*s) {
		h ^= (unsigned char)*s++;
		h *= 0x100000001b3ull;
	}
	return h;
}

uint64_t gx_hash_sources(const char *vs, const char *fs)
{
	uint64_t h = 0xcbf29ce484222325ull;
	h = fnv(h, prelude);
	h = fnv(h, vs);
	h = fnv(h, "\n--\n");
	return fnv(h, fs);
}

/* ---- vertex layouts ---- */
static const struct gx_layout_attr l_p2[] = { { "a_pos", 2, 0 } };
static const struct gx_layout_attr l_p2t2[] = { { "a_pos", 2, 0 }, { "a_uv", 2, 8 } };
static const struct gx_layout_attr l_p2t2c4[] = { { "a_pos", 2, 0 }, { "a_uv", 2, 8 }, { "a_col", 4, 16 } };
static const struct gx_layout_attr l_p4a4x4[] = { { "a_pos", 4, 0 }, { "a_attr0", 4, 16 }, { "a_attr1", 4, 32 },
						  { "a_attr2", 4, 48 }, { "a_attr3", 4, 64 } };
static const struct gx_layout_attr l_p4[] = { { "a_pos", 4, 0 } };
static const struct { const struct gx_layout_attr *a; unsigned n, stride; } layouts[GX_VL_COUNT] = {
	{ l_p2, 1, 8 }, { l_p2t2, 2, 16 }, { l_p2t2c4, 3, 32 }, { l_p4a4x4, 5, 80 }, { l_p4, 1, 16 },
};

unsigned gx_layout_attrs(enum gx_layout l, const struct gx_layout_attr **out)
{
	*out = layouts[l].a;
	return layouts[l].n;
}

unsigned gx_layout_stride(enum gx_layout l)
{
	return layouts[l].stride;
}

/* ---- copy a rectangle by a draw ---- */
static const char copy_vs[] =
	"layout(location = 0) in vec2 a_pos;\n"
	"layout(std140, binding = 0) uniform gx_ublock { vec4 u_dst_size; vec4 u_src_off; };\n"
	"void main() { gl_Position = gx_position(a_pos, u_dst_size.xy); }\n";
static const char copy_fs[] =
	"layout(std140, binding = 0) uniform gx_ublock { vec4 u_dst_size; vec4 u_src_off; };\n"
	"layout(binding = 0) uniform sampler2D u_src;\n"
	"layout(location = 0) out vec4 o_color;\n"
	"void main() { o_color = texelFetch(u_src, ivec2(floor(gl_FragCoord.xy) + u_src_off.xy), 0); }\n";
static gx_prog *copy_prog;

gx_prog *gx_common_copy_prog(void)
{
	static const char *const samplers[] = { "u_src", NULL };
	if (!copy_prog)
		copy_prog = gx_prog_create("gx_copy", copy_vs, copy_fs, GX_VL_P2, samplers);
	return copy_prog;
}

void gx_common_shutdown(void)
{
	if (copy_prog)
		gx_prog_destroy(copy_prog);
	copy_prog = NULL;
}

void gx_copy_rect(gx_tex *dst, int dx, int dy, gx_tex *src, int sx, int sy, int w, int h)
{
	gx_prog *p = gx_common_copy_prog();
	float u[8], *v;
	if (!p || w <= 0 || h <= 0)
		return;
	gx_set_target(dst);
	gx_scissor(dx, dy, w, h);
	gx_blend(GX_BLEND_NONE);
	gx_use(p);
	gx_bind_tex(0, src);
	u[0] = (float)gx_tex_width(dst);
	u[1] = (float)gx_tex_height(dst);
	u[2] = u[3] = 0.0f;
	u[4] = (float)(sx - dx);
	u[5] = (float)(sy - dy);
	u[6] = u[7] = 0.0f;
	gx_uniforms(u, sizeof(u));
	v = gx_vtx_alloc(6 * 2 * sizeof(float));
	v[0] = (float)dx;       v[1] = (float)dy;
	v[2] = (float)(dx + w); v[3] = (float)dy;
	v[4] = (float)(dx + w); v[5] = (float)(dy + h);
	v[6] = (float)dx;       v[7] = (float)dy;
	v[8] = (float)(dx + w); v[9] = (float)(dy + h);
	v[10] = (float)dx;      v[11] = (float)(dy + h);
	gx_draw_triangles(v, 6);
}
