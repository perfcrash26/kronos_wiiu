/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gx: the thin GL-style GPU layer of the Kronos Wii U renderer (wiiu/DESIGN-WiiU.md).
 *
 * Two back-ends with one API: gx_gx2.c (GX2 + CafeGLSL, the Wii U, shipped) and gx_gl.c (desktop GL 4.3 core, x86 under
 * Mesa, test only). Both run the SAME GLSL text and the same draw sequence; a back-end only translates calls. Keep it
 * that way (design 9.12, "x86 mirror drift"): logic that is not a 1:1 translation goes in the caller or in gx_common.c,
 * which both back-ends share.
 *
 * Conventions (both back-ends):
 * - Pixel coordinates: (0,0) is the first byte of the surface in memory ("top-left"), y grows with memory rows. Viewport,
 *   scissor, copy rectangles, upload rectangles and read-back all use them. In shaders, gl_FragCoord.xy and
 *   texelFetch(ivec2) use them too, and texture coordinate v = 0 is memory row 0.
 * - Vertex shaders place vertices with gx_position(pixel_xy, target_size) from the prelude (the only place the two
 *   back-ends differ: GX2's viewport puts NDC y = +1 at memory row 0, GL's puts NDC y = -1 there).
 * - GLSL sources have NO #version line: gx prepends its prelude (GX_PRELUDE_* in gx_common.c, "#version 430 core").
 * - Attribute names and layouts: fixed sets (gx_layout below), all float, interleaved in one buffer.
 * - Samplers: declared `layout(binding = N) uniform sampler2D <name>;` and named in slot order at program creation.
 * - One uniform block per program, `layout(std140, binding = 0) uniform gx_ublock { ... };`, used by either stage.
 *   The caller passes it as native 32-bit words (float/int/uint, std140 offsets, size a multiple of 16); the GX2
 *   back-end byte-swaps every word (GX2 reads uniform blocks as little-endian words), GL takes them as they are.
 * - Texels: R8 = one byte; RGBA8 = bytes R, G, B, A in memory order (a big-endian u32 0xRRGGBBAA). Read-back returns
 *   the same layout. (GX2 RGBA8 byte order in memory: checked on the console.)
 * - Colour values written by a shader are UNORM: an exact k/255 float stores k.
 */
#ifndef GX_H
#define GX_H
#include <stddef.h>
#include <stdint.h>

typedef struct gx_tex gx_tex;
typedef struct gx_prog gx_prog;

enum gx_format { GX_R8 = 0, GX_RGBA8 = 1 };

/* gx_tex_create flags */
#define GX_TEX_TARGET 1		/* also a render target (RGBA8 only): no CPU upload; read-back and copy_rect source */

/* vertex layouts: float attributes interleaved in this order; the shader declares the ones it uses, by these names, as
 * layout(location = k) in vecN <name>; with k = the attribute's index in the layout */
enum gx_layout {
	GX_VL_P2 = 0,		/* a_pos(vec2)                                          8 bytes */
	GX_VL_P2T2,		/* a_pos(vec2) a_uv(vec2)                               16 bytes */
	GX_VL_P2T2C4,		/* a_pos(vec2) a_uv(vec2) a_col(vec4)                   32 bytes */
	GX_VL_P4A4x4,		/* a_pos(vec4) a_attr0..a_attr3(vec4), VDP1 batches     80 bytes */
	GX_VL_P4,		/* a_pos(vec4): pixel xy + per-primitive values in zw   16 bytes */
	GX_VL_COUNT
};
unsigned gx_layout_stride(enum gx_layout l);

enum gx_blend {
	GX_BLEND_NONE = 0,	/* dst = src */
	GX_BLEND_ALPHA,		/* dst = src * src.a + dst * (1 - src.a); alpha the same */
	GX_BLEND_ADD,		/* dst = src + dst (saturating) */
	GX_BLEND_HALF,		/* dst = src * 0.5 + dst * 0.5 (fixed-function half-transparency approximation) */
};

/* device. gx_init sets up the GPU (GX2: WHBGfxInit on the calling thread, which then owns GX2; GL: a current context
 * must exist). Returns 0 on failure. */
int gx_init(void);
/* leaving: gx_quiesce while the app still owns the GPU (waits for the GPU to finish); gx_shutdown after ProcUI took
 * the foreground (GX2: WHBGfxShutdown only, as the Yabause player: no GPU wait, nothing freed) */
void gx_quiesce(void);
void gx_shutdown(void);
const char *gx_backend_name(void);	/* "gx2" / "gl" */

/* textures */
gx_tex *gx_tex_create(unsigned w, unsigned h, enum gx_format fmt, unsigned flags);
void gx_tex_destroy(gx_tex *t);
unsigned gx_tex_width(const gx_tex *t);
unsigned gx_tex_height(const gx_tex *t);
/* linear sub-rectangle from CPU memory (pitch in bytes). Not for render targets. Waits for the GPU if a queued draw may
 * still read the texture (the renderer proper uploads through a stream buffer + draw instead, design 1.3). */
void gx_tex_upload(gx_tex *t, unsigned x, unsigned y, unsigned w, unsigned h, const void *data, unsigned pitch);
/* bind to sampler slot (0..GX_MAX_SAMPLERS-1) of the bound program (after gx_use, which forgets the old binds);
 * nearest filtering, clamp to edge */
#define GX_MAX_SAMPLERS 8
void gx_bind_tex(unsigned slot, gx_tex *t);

/* render targets */
void gx_set_target(gx_tex *rt);		/* also sets viewport and scissor to the whole target */
void gx_viewport(int x, int y, int w, int h);
void gx_scissor(int x, int y, int w, int h);
void gx_clear(float r, float g, float b, float a);	/* the whole target, ignores the scissor */
void gx_blend(enum gx_blend mode);

/* programs. samplers: names in slot order, NULL-terminated (NULL = none). Returns NULL and logs on failure. */
gx_prog *gx_prog_create(const char *name, const char *vs, const char *fs, enum gx_layout layout,
			const char *const *samplers);
void gx_prog_destroy(gx_prog *p);
void gx_use(gx_prog *p);
/* the bound program's uniform block, copied at once (see the conventions above) */
void gx_uniforms(const void *data, unsigned size);
uint64_t gx_prog_hash(const gx_prog *p);	/* FNV-1a 64 of prelude + vs + "\n--\n" + fs: the shader cache key */

/* shader cache hook: called with the source hash before a compile and after a successful one. load returns non-zero
 * when it filled the back-end's compiled shader (opaque: GX2 = GX2VertexShader ** / GX2PixelShader **). The GX2 SD
 * cache is a stub for now (the Citra Wii U port's gx2_shader_cache.cpp is the model); GL ignores the hook. */
typedef struct gx_shader_cache {
	int (*load)(uint64_t hash, void *vs_out, void *ps_out);
	void (*store)(uint64_t hash, const void *vs, const void *ps);
	void (*release)(void *vs, void *ps);	/* frees what load made (not CafeGLSL's allocations) */
} gx_shader_cache;
void gx_set_shader_cache(const gx_shader_cache *c);
/* GX2: the SD shader cache (gx2_shcache.c), one file per program in dir (created); "" turns it off */
void gx_shader_cache_dir(const char *dir);

/* vertices: space in the per-frame vertex stream (valid until the GPU consumed the draw that uses it); write the
 * vertices, then draw. GX2 waits for the GPU when the stream wraps. */
void *gx_vtx_alloc(unsigned bytes);
void gx_draw_triangles(const void *vtx, unsigned count);	/* count vertices of the bound program's layout */

/* copy a rectangle of a render target into a GX_TEX_TARGET texture, by a draw (Cemu skips partial GX2CopySurfaceEx,
 * design 2). Leaves target = dst, viewport = dst, scissor = the copied rectangle, blend none and the internal copy
 * program bound: set them again after. */
void gx_copy_rect(gx_tex *dst, int dx, int dy, gx_tex *src, int sx, int sy, int w, int h);

/* read back a render target to CPU memory (rows from memory row 0, pitch in bytes; RGBA8 = R,G,B,A bytes). Drains the
 * GPU. Returns 0 on failure. */
int gx_readback(gx_tex *rt, void *dst, unsigned pitch);

/* end of a frame: GX2 shows rt (scaled to fit, aspect kept, TV + GamePad: drawn into TV/GamePad-size targets, copied
 * to the scan buffers in a WHBGfx frame; waits for the previous swap); GL: nothing. NULL = border colour only.
 * Keeps the caller's target, viewport and scissor; the program must be bound again. */
void gx_present(gx_tex *rt);

/* GPU timestamps (gpu_ts=1, for the utilization review; GX2 only, GL does nothing). Per composed frame:
 * gx_ts_frame at the frame's first GPU work (a top-of-pipe mark), gx_ts_mark(GX_TS_UPLOADED) before the compose,
 * (GX_TS_COMPOSED) after it, (GX_TS_PRESENTED) after gx_present: bottom-of-pipe marks, read back four frames later
 * so nothing waits. gx_ts_report writes the window since the last call (ms per stage p50/p90/max, GPU busy) and
 * resets. Cemu returns no valid marks: the line says so. */
enum { GX_TS_START, GX_TS_UPLOADED, GX_TS_COMPOSED, GX_TS_PRESENTED, GX_TS_N };
void gx_ts_enable(int on);
void gx_ts_frame(void);
void gx_ts_mark(int id);
void gx_ts_report(char *buf, unsigned size);

/* GX2: what a rendered texture gets invalidated with before it is sampled or copied: 0 COLOR_BUFFER | TEXTURE (default),
 * 1 TEXTURE only, 2 COLOR_BUFFER only (a Cemu experiment on stale render-target copies; GL ignores it) */
void gx_set_tex_invalidate(int mode);
unsigned gx_stream_wraps(void);	/* GX2: times the vertex / uniform stream ring wrapped (each drains the GPU) */

/* both back-ends: log sink (default stderr / OSReport) */
void gx_set_log(void (*fn)(const char *line));

/* ---- shared by the back-ends (gx_common.c) ---- */
const char *gx_prelude(void);			/* the back-end's prelude text */
void gx_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
uint64_t gx_hash_sources(const char *vs, const char *fs);
struct gx_layout_attr { const char *name; unsigned components; unsigned offset; };
/* attributes of a layout (count returned) */
unsigned gx_layout_attrs(enum gx_layout l, const struct gx_layout_attr **out);
/* back-end internals used by gx_common.c: the copy program */
gx_prog *gx_common_copy_prog(void);
void gx_common_shutdown(void);

#endif
