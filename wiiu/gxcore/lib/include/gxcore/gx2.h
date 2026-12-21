/* gxcore GX2 helpers: raw GX2 structs, for renderers that drive GX2 themselves (PSP native renderer, PPSSPP / Azahar
 * GX2 back-ends). GX2 builds only. Facts behind the defaults: docs/gx2-facts.md.
 * Threads: the GPU owner thread, except the pure init helpers (surface / texture / buffer descriptors), which only fill
 * structs and may run anywhere. */
#ifndef GXCORE_GX2_H
#define GXCORE_GX2_H
#include <stddef.h>
#include <stdint.h>
#include <gx2/context.h>
#include <gx2/sampler.h>
#include <gx2/shaders.h>
#include <gx2/surface.h>
#include <gx2/texture.h>
#include "gxcore/gx.h"
#ifdef __cplusplus
extern "C" {
#endif

/* ---- device ---- */
GX2ContextState *gxc_gx2_context(void);
enum { GXC_SAMPLER_NEAREST = 0, GXC_SAMPLER_LINEAR = 1 };
GX2Sampler *gxc_gx2_sampler(int kind);		/* clamp to edge */

/* ---- surfaces ---- */
/* component map for a texture format: R8 reads (r, 0, 0, 1); 565 needs A = 1 (0x00010205, the console returns zeros
 * with the default); everything else (r, g, b, a) */
uint32_t gxc_gx2_compmap(GX2SurfaceFormat f);
/* fill a 2D, one-mip descriptor (size / alignment / pitch computed, registers initialised). image may be NULL (set it
 * later, or gxc_gx2_surface_alloc). */
void gxc_gx2_texture_init(GX2Texture *t, GX2SurfaceFormat f, uint32_t w, uint32_t h, GX2TileMode tile, void *image);
/* the same with an explicit component map (selectors 0-3 = x y z w, 4 = 0, 5 = 1; one byte each, r g b a) */
void gxc_gx2_texture_init_map(GX2Texture *t, GX2SurfaceFormat f, uint32_t w, uint32_t h, GX2TileMode tile, void *image,
			      uint32_t compmap);
/* colour buffer; texture_too adds GX2_SURFACE_USE_TEXTURE (sampling it: see gxc_gx2_texture_of) */
void gxc_gx2_color_init(GX2ColorBuffer *cb, GX2SurfaceFormat f, uint32_t w, uint32_t h, GX2TileMode tile, int texture_too,
			void *image);
/* depth buffer (default tile mode; D16 = GX2_SURFACE_FORMAT_UNORM_R16, D24S8 = FLOAT_R24_X8 / UNORM_R24_X8),
 * depthClear = clear_value */
void gxc_gx2_depth_init(GX2DepthBuffer *db, GX2SurfaceFormat f, uint32_t w, uint32_t h, float clear_value, void *image);
/* MEM2 for a filled surface (its imageSize / alignment), zeroed, CPU cache flushed for the GPU. NULL: out of memory. */
void *gxc_gx2_surface_alloc(GX2Surface *s);
void gxc_gx2_surface_free(GX2Surface *s);
/* a texture view of a colour buffer's memory (same format, tile mode, pitch) */
void gxc_gx2_texture_of(GX2Texture *t, const GX2ColorBuffer *cb);
/* linear colour buffers bind at 256-byte boundaries (the base is rounded down): for a guest target at addr, bind at the
 * returned base and shift drawing right by *shift_px pixels (k2shift, exact on the console) */
static inline uint8_t *gxc_gx2_linear_base(uint8_t *addr, uint32_t bytes_per_pixel, uint32_t *shift_px)
{
	*shift_px = (uint32_t)((uintptr_t)addr & 255u) / bytes_per_pixel;
	return (uint8_t *)((uintptr_t)addr & ~(uintptr_t)255u);
}
/* linear target in CPU memory: wait for the GPU, drop stale CPU lines (the PSP renderer's frame end) */
void gxc_gx2_readback_linear(void *image, uint32_t bytes);

/* ---- programs (I4) ---- */
enum gxc_stage { GXC_VS = 0, GXC_PS = 1 };
typedef struct gxc_gx2_attr {
	const char *name;		/* shader input; skipped when the compiler dropped it */
	uint32_t buffer, offset;
	GX2AttribFormat format;
	uint32_t mask;			/* 0 = the format's default (missing components 0, w 1) */
	GX2EndianSwapMode swap;		/* GX2_ENDIAN_SWAP_DEFAULT for CPU-made floats; NONE for little-endian guest data */
	int per_instance;
} gxc_gx2_attr;
typedef struct gxc_gx2_program {
	GX2VertexShader *vs;
	GX2PixelShader *ps;
	GX2FetchShader fetch;
	void *fetch_mem;
	GX2ShaderMode mode;
	int compiled;			/* 1 = run-time compiler made vs / ps */
	char name[32];
	void *group;			/* private: the .gsh group */
} gxc_gx2_program;

/* offline .gsh group `index` (WHBGfxLoadGFDShaderGroup). mode = the mode it was compiled for
 * (glslcompiler --uniform-mode register / block). 0 on failure. */
int gxc_gx2_program_load_gsh(gxc_gx2_program *p, const char *name, const void *gsh, uint32_t index, GX2ShaderMode mode);
/* run-time compile of full GLSL sources (dev / diag builds with GXCORE_RUNTIME_COMPILER; the thread needs a 4 MB
 * stack). Without the compiler: 0 and a log line. */
int gxc_gx2_program_compile(gxc_gx2_program *p, const char *name, const char *vs, const char *fs, GX2ShaderMode mode);
int gxc_gx2_runtime_compiler_available(void);
/* fetch shader from a layout table. If no attribute of the table is used by the shader, one dummy attribute is built
 * (zeros, stride 0) on the shader's first input: Cemu's fetch-shader decompiler crashes on a fetch shader with none
 * (vertex pulling: declare one input, e.g. `in vec4 a_dummy;`, and bind gxc_gx2_bind_dummy_attribs). 0 on failure. */
int gxc_gx2_program_build_fetch(gxc_gx2_program *p, const gxc_gx2_attr *a, unsigned n);
void gxc_gx2_bind_dummy_attribs(uint32_t buffer);	/* 64 zero bytes at stride 0 */
void gxc_gx2_program_use(const gxc_gx2_program *p);	/* shader mode + fetch + vertex + pixel shader */
void gxc_gx2_program_free(gxc_gx2_program *p);		/* waits for the GPU first */
/* name lookups (-1 = not found / dropped by the compiler) */
int gxc_gx2_uniform_offset(const gxc_gx2_program *p, enum gxc_stage s, const char *name);	/* register mode */
int gxc_gx2_block_location(const gxc_gx2_program *p, enum gxc_stage s, const char *name);	/* block mode */
int gxc_gx2_sampler_location(const gxc_gx2_program *p, enum gxc_stage s, const char *name);
int gxc_gx2_attrib_location(const gxc_gx2_program *p, const char *name);
uint32_t gxc_gx2_attrib_default_mask(GX2AttribFormat f);
/* register-mode uniforms; off < 0 is ignored (a uniform the compiler dropped) */
void gxc_gx2_set_uniform(enum gxc_stage s, int off, const float *v, uint32_t vec4s);

/* ---- portable layer bridge ---- */
/* a gxc_tex over caller-owned GX2 memory (not freed by gxc_tex_destroy): a guest target in place, presented or copied
 * through gx.h. cb may be NULL (texture only). */
gxc_tex *gxc_tex_wrap_gx2(const GX2Texture *t, const GX2ColorBuffer *cb);
const GX2Texture *gxc_tex_gx2_texture(const gxc_tex *t);
GX2ColorBuffer *gxc_tex_gx2_color(gxc_tex *t);	/* NULL: not a target */
void gxc_tex_mark_rendered(gxc_tex *t);		/* the caller drew to it with raw GX2 */
const gxc_gx2_program *gxc_prog_gx2(const gxc_prog *p);

/* the gx.h layer's stream (vertices + uniform blocks), shared by raw users who mix both */
struct gxc_stream *gxc_gx_stream(void);

/* present path A/B, for benches (gxpbench): 0 = the default (WHBGfx's MEM1 colour-buffer memory, one full-screen pass).
 * OWN: screens in gxcore-allocated MEM2 targets (the path before 12-12); CLEAR: clear + a picture quad. */
#define GXC_GX2_PRESENT_OWN 1u
#define GXC_GX2_PRESENT_CLEAR 2u
void gxc_gx2_present_path(unsigned flags);

#ifdef __cplusplus
}
#endif
#endif
