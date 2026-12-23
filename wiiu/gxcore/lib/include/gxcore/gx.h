/* gxcore gx: the portable draw layer (from Kronos's gx). Two back-ends, one API: GX2 (shipped) and desktop GL 4.3
 * (x86 twin under Mesa, tests). Both run the same GLSL text (prelude.h) and the same call sequence; a back-end only
 * translates calls. Logic that is not a 1:1 translation lives in the shared code (copy by draw) or in the caller.
 *
 * Conventions (both back-ends):
 * - Pixel coordinates: (0,0) is the first byte of the surface in memory, y grows with memory rows. Viewport, scissor,
 *   copy rectangles, uploads and read-back use them; in shaders gl_FragCoord.xy and texelFetch too; texture v = 0 is
 *   memory row 0. Vertex shaders place vertices with gx_position(pixel, size).
 * - Vertex layouts: float32 or unorm8 attributes interleaved in one buffer, matched to shader inputs by name
 *   (`layout(location = k) in vecN <name>;` with k = the attribute's index). Built-ins below; guests register theirs.
 * - Samplers: `layout(binding = N) uniform sampler2D <name>;`, named in slot order in the program descriptor.
 * - Uniforms: one block a program, `layout(std140, binding = 0) uniform gx_ublock { ... };`, either stage. The caller
 *   passes native 32-bit words (std140 offsets, size a multiple of 16); GX2 byte-swaps them into the stream.
 * - Texels: R8 = one byte; RGBA8 = bytes R, G, B, A in memory order. Read-back returns the same layout.
 *
 * Threads: every call on the GPU owner thread (device.h). */
#ifndef GXCORE_GX_H
#define GXCORE_GX_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct gxc_tex gxc_tex;
typedef struct gxc_prog gxc_prog;
struct gxc_frame_timer;		/* timer.h */

enum gxc_format { GXC_R8 = 0, GXC_RGBA8 = 1 };
#define GXC_TEX_TARGET 1u	/* also a render target (RGBA8): tiled, no CPU upload; read-back and copy source */

/* ---- vertex layouts ---- */
enum gxc_attr_type { GXC_ATTR_F32 = 0, GXC_ATTR_UNORM8 = 1 };
typedef struct gxc_attr {
	const char *name;
	uint8_t components;		/* 1..4 (UNORM8: 4) */
	uint8_t type;			/* enum gxc_attr_type */
	uint16_t offset;
} gxc_attr;
#define GXC_MAX_ATTRS 8
#define GXC_MAX_LAYOUTS 32
/* built-in layouts (ids): */
enum {
	GXC_VL_P2 = 0,		/* a_pos(vec2)                         8 bytes */
	GXC_VL_P2T2,		/* a_pos(vec2) a_uv(vec2)              16 bytes */
	GXC_VL_P2T2C4,		/* a_pos(vec2) a_uv(vec2) a_col(vec4)  32 bytes */
	GXC_VL_P4,		/* a_pos(vec4)                         16 bytes */
	GXC_VL_BUILTIN
};
/* a guest layout (any thread before use; attrs copied, names must stay valid). Returns its id, -1 when full. */
int gxc_layout_register(const gxc_attr *attrs, unsigned n, unsigned stride);
unsigned gxc_layout_stride(int layout);
unsigned gxc_layout_attrs(int layout, const gxc_attr **out);

enum gxc_blend {
	GXC_BLEND_NONE = 0,	/* dst = src */
	GXC_BLEND_ALPHA,	/* dst = src * src.a + dst * (1 - src.a) */
	GXC_BLEND_ADD,		/* dst = src + dst (saturating) */
	GXC_BLEND_HALF,		/* dst = (src + dst) / 2 (constant alpha 0.5) */
};

/* ---- textures and targets ---- */
gxc_tex *gxc_tex_create(unsigned w, unsigned h, enum gxc_format fmt, unsigned flags);
void gxc_tex_destroy(gxc_tex *t);		/* waits for the GPU if a queued command may use it */
unsigned gxc_tex_width(const gxc_tex *t);
unsigned gxc_tex_height(const gxc_tex *t);
/* linear sub-rectangle from CPU memory (pitch in bytes); not for targets. Waits for the GPU only if a submitted draw
 * sampled the texture since its last upload. */
void gxc_tex_upload(gxc_tex *t, unsigned x, unsigned y, unsigned w, unsigned h, const void *data, unsigned pitch);
#define GXC_MAX_SAMPLERS 8
/* sampler slot of the bound program (after gxc_use, which forgets earlier binds); nearest, clamp. A texture drawn to
 * since its last flush is flushed first (render-to-texture hazard). */
void gxc_bind_tex(unsigned slot, gxc_tex *t);
void gxc_bind_tex_linear(unsigned slot, gxc_tex *t);	/* the same, bilinear */

void gxc_set_target(gxc_tex *rt);	/* also viewport + scissor = whole target */
void gxc_viewport(int x, int y, int w, int h);
void gxc_scissor(int x, int y, int w, int h);
void gxc_clear(float r, float g, float b, float a);	/* whole target, ignores the scissor */
void gxc_blend(enum gxc_blend mode);

/* ---- programs ---- */
typedef struct gxc_prog_desc {
	const char *name;
	const char *vs, *fs;		/* GLSL without #version (prelude.h); the GL twin and the GX2 run-time compiler */
	const void *gsh;		/* GX2: offline .gsh (block uniform mode) compiled from prelude + vs + fs; preferred */
	unsigned gsh_index;
	int layout;			/* layout id */
	const char *const *samplers;	/* names in slot order, NULL-terminated; NULL = none */
} gxc_prog_desc;
/* GX2: gsh if given, else the run-time compiler if this build has it (GXCORE_RUNTIME_COMPILER, dev / diag builds);
 * GL: the text. NULL and a log line on failure. */
gxc_prog *gxc_prog_create(const gxc_prog_desc *d);
void gxc_prog_destroy(gxc_prog *p);
void gxc_use(gxc_prog *p);
void gxc_uniforms(const void *data, unsigned size);	/* the bound program's block (see conventions) */
const char *gxc_prog_name(const gxc_prog *p);

/* ---- vertices and draws ---- */
/* space in the per-draw stream (stream.h): valid until the draw that uses it is issued */
void *gxc_vtx_alloc(unsigned bytes);
void gxc_draw_triangles(const void *vtx, unsigned count);	/* count vertices of the bound program's layout */

/* ---- copy, read-back, present ---- */
/* copy a rectangle of a target into a GXC_TEX_TARGET texture by a draw (Cemu skips partial GX2CopySurfaceEx). Leaves
 * target = dst, viewport = dst, scissor = the rectangle, blend none and the copy program bound. */
void gxc_copy_rect(gxc_tex *dst, int dx, int dy, gxc_tex *src, int sx, int sy, int w, int h);
/* whole target to CPU memory (rows from memory row 0, pitch in bytes). Drains the GPU. 0 on failure. */
int gxc_readback(gxc_tex *rt, void *dst, unsigned pitch);

enum gxc_present_scale { GXC_PRESENT_NEAREST = 0, GXC_PRESENT_LINEAR, GXC_PRESENT_INTEGER };
void gxc_present_set_scale(enum gxc_present_scale s);
/* the picture's display size: present fits (and INTEGER multiplies) this w x h instead of rt's texel size and stretches
 * rt to it, for guest modes whose dots are not square (a doubled width or line count shown at the normal shape).
 * 0 x 0 = rt's own size (the default). Kept until set again; applies to every later present. GL: ignored. */
void gxc_present_set_display_size(unsigned w, unsigned h);
/* the rectangle present gives a pic_w x pic_h picture (texels or display size) on a scr_w x scr_h screen: x, y, w, h in
 * screen pixels (x, y whole). Pure; every back-end (tests, shots). */
struct gxc_present_rect { float x, y, w, h; };
void gxc_present_fit(unsigned scr_w, unsigned scr_h, unsigned pic_w, unsigned pic_h, enum gxc_present_scale s,
		     struct gxc_present_rect *r);
/* TV picture size; the TV scaler fills the screen from it. Present GPU time scales with its pixels (draw + scan copy).
 * AUTO = WHBGfx's (1920x1080 on a 1080i/p system setting, 1280x720 on 720p, else 854x480). Others: gxcore sets its own
 * TV scan buffer (MEM2) at the next present and again after each ProcUI acquire. 480P is the GamePad's size: one
 * picture serves both screens. GL: ignored. */
enum gxc_present_tv { GXC_TV_AUTO = 0, GXC_TV_1080P, GXC_TV_720P, GXC_TV_480P };
void gxc_present_set_tv(enum gxc_present_tv tv);
/* the picture present last copied to a screen (read-back, shots), NULL before the first present; overwritten by the
 * next present. GL: NULL. */
enum gxc_screen { GXC_SCREEN_TV = 0, GXC_SCREEN_DRC = 1 };
gxc_tex *gxc_present_screen(enum gxc_screen s);
/* rt scaled to fit (aspect kept: rt's size or the display size) on the TV and the GamePad: one full-screen pass a
 * picture (rt inside, border colour around: every pixel written once, no clear) into WHBGfx's TV / GamePad
 * colour-buffer memory (MEM1), both drawn, then both scan copies, then the swap. NULL = border colour only. Keeps the
 * caller's target, viewport and scissor; the program must be bound again.
 * gxc_present blocks as WHBGfx does: waits for the previous flip before drawing (WHBGfxBeginRender) and for the GPU
 * after the swap (GX2DrawDone, as WHBGfxFinishRender). gxc_present_try never waits: GXC_PRESENT_BUSY at once when a flip
 * is still pending (nothing drawn; the caller keeps, replaces or drops the frame: its pacing policy), else draws, swaps
 * and returns without GX2DrawDone (at most one swap in flight). GL: nothing (DONE). */
enum { GXC_PRESENT_DONE = 0, GXC_PRESENT_BUSY = 1 };
int gxc_present(gxc_tex *rt);
int gxc_present_try(gxc_tex *rt);
/* 1 while the last swap is not on screen yet (gxc_present would wait, gxc_present_try returns BUSY). GL: 0. */
int gxc_present_pending(void);
/* frame-timer marks (timer.h) for the next present call only (0 = none): `before_copy` after the TV / GamePad draws,
 * `before_swap` after the two scan-buffer copies, `after_swap` right after the swap is queued. Splits the present's GPU
 * work from the waits for the scan buffer and the flip. Cleared by that present (also when it returns BUSY). */
void gxc_present_marks(struct gxc_frame_timer *ft, unsigned before_copy, unsigned before_swap, unsigned after_swap);

typedef struct gxc_gx_stats {
	uint64_t draws, uploads, upload_waits, copies, readbacks, presents, present_busy, rt_flushes;
	uint64_t present_wait_us;	/* CPU time inside gxc_present / gxc_present_try (flip and GPU waits included) */
} gxc_gx_stats;
gxc_gx_stats gxc_gx_stats_get(void);

/* back-end internals shared by gx_copy.c */
gxc_prog *gxc_internal_copy_prog(void);
void gxc_internal_shutdown(void);

#ifdef __cplusplus
}
#endif
#endif
