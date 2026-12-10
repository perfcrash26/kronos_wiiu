/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* gx on GX2 (the Wii U): shaders compiled at run time by CafeGLSL, patterned on the Citra
 * Wii U GX2 renderer (gx2_util.cpp StreamBuffer / CompileProgram / FinishProgram, gx2_texture_runtime.cpp surfaces) and
 * the Yabause Wii U present path (wiiu/common/present_gx2.c there: WHBGfx, TV + GamePad).
 * GX2 belongs to the thread (core) that called gx_init; every gx call must come from it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cafeglsl/CafeGLSLCompiler.h>
#include <coreinit/cache.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/time.h>
#include <gx2/clear.h>
#include <gx2/context.h>
#include <gx2/draw.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/sampler.h>
#include <gx2/shaders.h>
#include <gx2/state.h>
#include <gx2/surface.h>
#include <gx2/swap.h>
#include <gx2/texture.h>
#include <gx2/utils.h>
#include <whb/gfx.h>
#include "gx.h"

struct gx_tex {
	GX2Texture tex;
	GX2ColorBuffer cb;		/* GX_TEX_TARGET only */
	enum gx_format fmt;
	unsigned flags;
	int rendered;			/* drawn to since the last colour-buffer flush (flush before sampling/reading) */
	uint32_t used;			/* drain epoch of the last draw that sampled it */
};

struct gx_prog {
	GX2VertexShader *vs;
	GX2PixelShader *ps;
	GX2FetchShader fetch;
	void *fetch_mem;
	int32_t vs_block, ps_block;
	int32_t sampler[GX_MAX_SAMPLERS];
	enum gx_layout layout;
	uint64_t hash;
	char name[32];
	const gx_shader_cache *loaded_by;	/* the cache that made vs/ps (freed by it), NULL: CafeGLSL's */
};

static void free_shaders(gx_prog *p)
{
	if (p->loaded_by && p->loaded_by->release)
		p->loaded_by->release(p->vs, p->ps);
	else
		FreeShaders(p->vs, p->ps);
	p->vs = NULL;
	p->ps = NULL;
}

static GX2ContextState *ctx;
static GX2Sampler sampler_nearest, sampler_linear;
static int present_sync, present_scale;	/* gxinv bit 16: drain the GPU after every present; bits 17-18: present
					   scaling 0 nearest (default), 1 linear, 2 integer ratio (compared on the console) */
static gx_prog *cur_prog;
static gx_tex *cur_target;
static gx_tex *bound[GX_MAX_SAMPLERS];
static const gx_shader_cache *cache;
static int up;
static int stream_page_align;
static int inv_mode, fill_pattern;	/* gx_set_tex_invalidate; fill_pattern: new targets start as 0xA5 bytes (shows guest-RAM reloads) */
/* GX2DrawDone count: a texture whose `used` equals it may still be read by a queued draw */
static uint32_t epoch = 1;

/* ---- stream ring for vertices and uniform blocks (as Citra's gx2_util.cpp StreamBuffer): wrapping waits for the GPU ---- */
#define STREAM_SIZE (4u << 20)
static uint8_t *stream;
static uint32_t stream_pos;

static void drain(void)
{
	GX2DrawDone();
	epoch++;
}

static unsigned wraps;
unsigned gx_stream_wraps(void)
{
	return wraps;
}

static void *stream_alloc(uint32_t size, uint32_t align)
{
	if (stream_page_align) {	/* gxinv bit 4: every allocation on its own 1 KB pages (Cemu buffer-cache page) */
		align = align < 1024 ? 1024 : align;
		size = (size + 1023) & ~1023u;
	}
	uint32_t start = (stream_pos + align - 1) & ~(align - 1);
	if (start + size > STREAM_SIZE) {
		wraps++;
		drain();
		start = 0;
	}
	stream_pos = start + size;
	return stream + start;
}

/* GX2 reads uniform blocks as little-endian 32-bit words (as Citra's gx2_util.h CopySwapped32) */
static void copy_swapped32(void *dst, const void *src, unsigned size)
{
	uint32_t *o = dst;
	const uint32_t *in = src;
	unsigned i;
	for (i = 0; i < size / 4; i++)
		o[i] = __builtin_bswap32(in[i]);
}

const char *gx_backend_name(void)
{
	return "gx2";
}

static void default_state(void)
{
	GX2SetDepthOnlyControl(FALSE, FALSE, GX2_COMPARE_FUNC_ALWAYS);
	GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW, FALSE, FALSE);
	GX2SetAlphaTest(FALSE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
	GX2SetColorControl(GX2_LOGIC_OP_COPY, 0, FALSE, TRUE);
	GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA, 0, 0, 0, 0, 0, 0, 0);
	GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);
}

int gx_init(void)
{
	if (!WHBGfxInit())
		return 0;
	InitGLSLCompiler();
	gx_log("gx: GX2, %s", GetGLSLCompilerVersion());
	ctx = MEMAllocFromDefaultHeapEx(sizeof(GX2ContextState), GX2_CONTEXT_STATE_ALIGNMENT);
	stream = MEMAllocFromDefaultHeapEx(STREAM_SIZE, GX2_UNIFORM_BLOCK_ALIGNMENT);
	if (!ctx || !stream)
		return 0;
	memset(ctx, 0, sizeof(*ctx));
	GX2SetupContextStateEx(ctx, TRUE);
	GX2SetContextState(ctx);
	default_state();
	GX2InitSampler(&sampler_nearest, GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_POINT);
	GX2InitSampler(&sampler_linear, GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_LINEAR);
	up = 1;
	return 1;
}

/* ---- GPU timestamps (gx.h; from nullDC's gpu_ts, wiiu/present_gx2.cpp) ---- */
extern void GX2SampleBottomGPUCycle(uint64_t *out);	/* gx2.rpl exports, not in wut's headers */
extern void GX2SampleTopGPUCycle(uint64_t *out);
#define TS_FRAMES 8	/* ring of frames; frame k is read at frame k + TS_LAG */
#define TS_LAG 4
#define TS_STRIDE 8	/* u64 slots per frame: 64 bytes, no shared cache line between frames */
#define TS_MAX 400	/* frames per report window */
static int ts_on;
static uint64_t *ts_ring;
static uint32_t ts_k;	/* frames begun */
static OSTime ts_cpu[TS_FRAMES];
static float ts_ms[3][TS_MAX];	/* cycles per stage: upload (upper bound), compose, present */
static unsigned ts_n, ts_invalid, ts_late;
static double ts_busy_hi, ts_busy_lo;	/* cycles: from the frame's start (or the last frame's end), and compose+present */
static uint64_t ts_prev_end, ts_first_gpu, ts_last_gpu;
static OSTime ts_first_cpu, ts_last_cpu, ts_window_cpu;

void gx_ts_enable(int on)
{
	ts_on = on;
}

static void ts_read(uint32_t k)
{
	uint64_t *s = ts_ring + (k % TS_FRAMES) * TS_STRIDE;
	uint64_t st, up, co, pr;
	DCInvalidateRange(s, TS_STRIDE * sizeof(uint64_t));
	st = s[GX_TS_START], up = s[GX_TS_UPLOADED], co = s[GX_TS_COMPOSED], pr = s[GX_TS_PRESENTED];
	if (!st || !pr) {	/* not composed (skipped) or not written yet */
		if (st && up)
			ts_late++;
		return;
	}
	if (st == ~0ull || pr == ~0ull || up == ~0ull || co == ~0ull) {
		ts_invalid++;
		return;
	}
	if (!(up >= st && co >= up && pr >= co)) {
		ts_invalid++;
		return;
	}
	{
		uint64_t from = ts_prev_end > st ? ts_prev_end : st;
		if (ts_n < TS_MAX) {
			ts_ms[0][ts_n] = up > from ? (float)(up - from) : 0.0f;
			ts_ms[1][ts_n] = (float)(co - up);
			ts_ms[2][ts_n] = (float)(pr - co);
			ts_n++;
		}
		ts_busy_hi += (double)(pr - from);
		ts_busy_lo += (double)(pr - up);
		ts_prev_end = pr;
	}
	if (!ts_first_gpu) {
		ts_first_gpu = st;
		ts_first_cpu = ts_cpu[k % TS_FRAMES];
	}
	ts_last_gpu = st;
	ts_last_cpu = ts_cpu[k % TS_FRAMES];
}

void gx_ts_frame(void)
{
	uint64_t *s;
	if (!ts_on || !up)
		return;
	if (!ts_ring) {
		ts_ring = MEMAllocFromDefaultHeapEx(TS_FRAMES * TS_STRIDE * sizeof(uint64_t), 64);
		if (!ts_ring)
			return;
		memset(ts_ring, 0, TS_FRAMES * TS_STRIDE * sizeof(uint64_t));
		DCFlushRange(ts_ring, TS_FRAMES * TS_STRIDE * sizeof(uint64_t));
		ts_window_cpu = OSGetSystemTime();
	}
	ts_k++;
	if (ts_k > TS_LAG)
		ts_read(ts_k - TS_LAG);
	s = ts_ring + (ts_k % TS_FRAMES) * TS_STRIDE;
	memset(s, 0, TS_STRIDE * sizeof(uint64_t));
	DCFlushRange(s, TS_STRIDE * sizeof(uint64_t));
	ts_cpu[ts_k % TS_FRAMES] = OSGetSystemTime();
	GX2SampleTopGPUCycle(&s[GX_TS_START]);
}

void gx_ts_mark(int id)
{
	if (ts_on && ts_ring && ts_k && id > GX_TS_START && id < GX_TS_N)
		GX2SampleBottomGPUCycle(&ts_ring[(ts_k % TS_FRAMES) * TS_STRIDE + id]);
}

static int cmp_float(const void *a, const void *b)
{
	float x = *(const float *)a, y = *(const float *)b;
	return x < y ? -1 : x > y;
}

void gx_ts_report(char *buf, unsigned size)
{
	static const char *const name[3] = { "upload", "compose", "present" };
	OSTime now = OSGetSystemTime();
	double span_us = ts_window_cpu ? (double)OSTicksToMicroseconds(now - ts_window_cpu) : 0.0;
	double cpu_us = (double)OSTicksToMicroseconds(ts_last_cpu - ts_first_cpu);
	double rate = cpu_us > 0 && ts_last_gpu > ts_first_gpu ? (double)(ts_last_gpu - ts_first_gpu) / cpu_us : 0.0;
	unsigned len = 0, i;
	if (!size)
		return;
	buf[0] = 0;
	if (!ts_on)
		return;
	if (!ts_n || rate <= 0) {
		snprintf(buf, size, "frames=0 invalid=%u late=%u (no valid GPU timestamps: Cemu gives none)", ts_invalid, ts_late);
	} else {
		len = snprintf(buf, size, "frames=%u", ts_n);
		for (i = 0; i < 3 && len < size; i++) {
			float *v = ts_ms[i];
			double k = 1.0 / rate / 1000.0;	/* cycles -> ms */
			qsort(v, ts_n, sizeof(float), cmp_float);
			len += snprintf(buf + len, size - len, " %s_ms=%.2f/%.2f/%.2f", name[i], v[ts_n / 2] * k,
					v[ts_n * 9 / 10] * k, v[ts_n - 1] * k);
		}
		if (len < size)
			snprintf(buf + len, size - len, " gpu_busy_lo_pct=%.1f gpu_busy_hi_pct=%.1f cycles_per_us=%.2f invalid=%u late=%u",
				 span_us > 0 ? ts_busy_lo / rate / span_us * 100.0 : 0.0,
				 span_us > 0 ? ts_busy_hi / rate / span_us * 100.0 : 0.0, rate, ts_invalid, ts_late);
	}
	ts_n = ts_invalid = ts_late = 0;
	ts_busy_hi = ts_busy_lo = 0;
	ts_first_gpu = ts_last_gpu = 0;
	ts_window_cpu = now;
}

/* GX2 shuts down only after ProcUI has released the foreground (as the Yabause Wii U port's present_gx2.c); buffers go with the process */
void gx_quiesce(void)
{
	if (up)
		drain();
}

/* An early build hung after ProcUI said EXITING with GX2DrawDone, program frees and DestroyGLSLCompiler here: after the foreground
 * is gone only WHBGfxShutdown, exactly as the Yabause player (present_gx2.c), which exits cleanly on the console */
void gx_shutdown(void)
{
	if (!up)
		return;
	up = 0;
	WHBGfxShutdown();
}

/* ---- textures ---- */
gx_tex *gx_tex_create(unsigned w, unsigned h, enum gx_format fmt, unsigned flags)
{
	gx_tex *t = calloc(1, sizeof(*t));
	GX2Surface *s;
	if (!t)
		return NULL;
	t->fmt = fmt;
	t->flags = flags;
	s = &t->tex.surface;
	s->dim = GX2_SURFACE_DIM_TEXTURE_2D;
	s->width = w;
	s->height = h;
	s->depth = 1;
	s->mipLevels = 1;
	s->format = fmt == GX_R8 ? GX2_SURFACE_FORMAT_UNORM_R8 : GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
	s->aa = GX2_AA_MODE1X;
	/* render targets tiled (GPU speed; read back by a GPU copy into a linear surface), textures linear (CPU upload
	 * by rows) */
	s->use = (flags & GX_TEX_TARGET) ? (GX2SurfaceUse)(GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER)
					 : GX2_SURFACE_USE_TEXTURE;
	s->tileMode = (flags & GX_TEX_TARGET) ? GX2_TILE_MODE_DEFAULT : GX2_TILE_MODE_LINEAR_ALIGNED;
	GX2CalcSurfaceSizeAndAlignment(s);
	s->image = MEMAllocFromDefaultHeapEx(s->imageSize, s->alignment);
	if (!s->image) {
		free(t);
		return NULL;
	}
	memset(s->image, (flags & GX_TEX_TARGET) ? fill_pattern : 0, s->imageSize);	/* GX2 memory is not zeroed */
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, s->image, s->imageSize);
	t->tex.viewFirstMip = 0;
	t->tex.viewNumMips = 1;
	t->tex.viewFirstSlice = 0;
	t->tex.viewNumSlices = 1;
	/* R8 reads (r, 0, 0, 1) as GL does: selectors 0-3 = x y z w, 4 = 0, 5 = 1 */
	t->tex.compMap = fmt == GX_R8 ? 0x00040405 : 0x00010203;
	GX2InitTextureRegs(&t->tex);
	if (flags & GX_TEX_TARGET) {
		t->cb.surface = *s;
		t->cb.viewMip = 0;
		t->cb.viewFirstSlice = 0;
		t->cb.viewNumSlices = 1;
		GX2InitColorBufferRegs(&t->cb);
	}
	return t;
}

void gx_tex_destroy(gx_tex *t)
{
	if (!t)
		return;
	drain();	/* the GPU may still reference it */
	if (cur_target == t)
		cur_target = NULL;
	MEMFreeToDefaultHeap(t->tex.surface.image);
	free(t);
}

unsigned gx_tex_width(const gx_tex *t) { return t->tex.surface.width; }
unsigned gx_tex_height(const gx_tex *t) { return t->tex.surface.height; }

void gx_tex_upload(gx_tex *t, unsigned x, unsigned y, unsigned w, unsigned h, const void *data, unsigned pitch)
{
	unsigned bpp = t->fmt == GX_R8 ? 1 : 4, row;
	uint8_t *img = t->tex.surface.image;
	unsigned spitch = t->tex.surface.pitch * bpp;	/* surface pitch is in texels */
	if (t->flags & GX_TEX_TARGET)
		return;
	if (t->used == epoch)
		drain();
	for (row = 0; row < h; row++)
		memcpy(img + (y + row) * spitch + x * bpp, (const uint8_t *)data + row * pitch, w * bpp);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, img + y * spitch, h * spitch);
}

void gx_set_tex_invalidate(int mode)
{
	inv_mode = mode & 3;
	fill_pattern = (mode & 8) ? 0xA5 : 0;
	stream_page_align = (mode & 16) != 0;
	present_sync = (mode >> 16) & 1;
	present_scale = (mode >> 17) & 3;
}

static void flush_rendered(gx_tex *t)
{
	if (t->rendered) {
		GX2Invalidate(inv_mode == 1 ? GX2_INVALIDATE_MODE_TEXTURE : inv_mode == 2 ? GX2_INVALIDATE_MODE_COLOR_BUFFER :
			      (GX2InvalidateMode)(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE),
			      t->tex.surface.image, t->tex.surface.imageSize);
		t->rendered = 0;
	}
}

void gx_bind_tex(unsigned slot, gx_tex *t)
{
	if (slot >= GX_MAX_SAMPLERS)
		return;
	bound[slot] = t;
	if (!t || !cur_prog || cur_prog->sampler[slot] < 0)
		return;
	flush_rendered(t);
	GX2SetPixelTexture(&t->tex, cur_prog->sampler[slot]);
	GX2SetPixelSampler(&sampler_nearest, cur_prog->sampler[slot]);
}

/* ---- render targets ---- */
void gx_set_target(gx_tex *rt)
{
	cur_target = rt;
	GX2SetColorBuffer(&rt->cb, GX2_RENDER_TARGET_0);
	gx_viewport(0, 0, rt->tex.surface.width, rt->tex.surface.height);
	gx_scissor(0, 0, rt->tex.surface.width, rt->tex.surface.height);
}

static int vp[4], sc[4];	/* last viewport and scissor (restored after gx_present) */

void gx_viewport(int x, int y, int w, int h)
{
	vp[0] = x; vp[1] = y; vp[2] = w; vp[3] = h;
	GX2SetViewport((float)x, (float)y, (float)w, (float)h, 0.0f, 1.0f);
}

void gx_scissor(int x, int y, int w, int h)
{
	sc[0] = x; sc[1] = y; sc[2] = w; sc[3] = h;
	GX2SetScissor(x, y, w, h);
}

void gx_clear(float r, float g, float b, float a)
{
	if (!cur_target)
		return;
	/* GX2ClearColor draws with its own state: put ours back (as WHBGfxClearColor does) */
	GX2ClearColor(&cur_target->cb, r, g, b, a);
	GX2SetContextState(ctx);
	cur_target->rendered = 1;
}

void gx_blend(enum gx_blend mode)
{
	GX2BlendMode s = GX2_BLEND_MODE_ONE, d = GX2_BLEND_MODE_ZERO;
	switch (mode) {
	case GX_BLEND_NONE:
		GX2SetColorControl(GX2_LOGIC_OP_COPY, 0, FALSE, TRUE);
		return;
	case GX_BLEND_ALPHA:
		s = GX2_BLEND_MODE_SRC_ALPHA;
		d = GX2_BLEND_MODE_INV_SRC_ALPHA;
		break;
	case GX_BLEND_ADD:
		s = d = GX2_BLEND_MODE_ONE;
		break;
	case GX_BLEND_HALF:
		GX2SetBlendConstantColor(0.0f, 0.0f, 0.0f, 0.5f);
		s = d = GX2_BLEND_MODE_CONSTANT_ALPHA;
		break;
	}
	GX2SetBlendControl(GX2_RENDER_TARGET_0, s, d, GX2_BLEND_COMBINE_MODE_ADD, TRUE, s, d,
			   GX2_BLEND_COMBINE_MODE_ADD);
	GX2SetColorControl(GX2_LOGIC_OP_COPY, 1, FALSE, TRUE);
}

/* ---- programs ---- */
static char *with_prelude(const char *src)
{
	const char *pre = gx_prelude();
	size_t a = strlen(pre), b = strlen(src);
	char *s = malloc(a + b + 1);
	if (s) {
		memcpy(s, pre, a);
		memcpy(s + a, src, b + 1);
	}
	return s;
}

static int32_t block_loc(uint32_t n, const GX2UniformBlock *b)
{
	uint32_t i;
	for (i = 0; i < n; i++)
		if (!strcmp(b[i].name, "gx_ublock"))
			return (int32_t)b[i].offset;
	return -1;
}

/* the fetch shader for the program's layout (as Citra's gx2_util.cpp FinishProgram): attributes the compiler dropped are
 * skipped; destination selects read missing components as 0, w as 1 */
static int build_fetch(gx_prog *p)
{
	static const uint32_t masks[] = { 0, 0x00040405, 0x00010405, 0x00010205, 0x00010203 };
	static const GX2AttribFormat formats[] = { GX2_ATTRIB_FORMAT_FLOAT_32, GX2_ATTRIB_FORMAT_FLOAT_32,
						   GX2_ATTRIB_FORMAT_FLOAT_32_32, GX2_ATTRIB_FORMAT_FLOAT_32_32_32,
						   GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32 };
	GX2AttribStream st[8];
	const struct gx_layout_attr *a;
	unsigned n = gx_layout_attrs(p->layout, &a), i, j, k = 0;
	uint32_t size;
	for (i = 0; i < n; i++) {
		for (j = 0; j < p->vs->attribVarCount; j++)
			if (!strcmp(p->vs->attribVars[j].name, a[i].name))
				break;
		if (j == p->vs->attribVarCount)
			continue;
		memset(&st[k], 0, sizeof(st[k]));
		st[k].location = p->vs->attribVars[j].location;
		st[k].buffer = 0;
		st[k].offset = a[i].offset;
		st[k].format = formats[a[i].components];
		st[k].type = GX2_ATTRIB_INDEX_PER_VERTEX;
		st[k].aluDivisor = 0;
		st[k].mask = masks[a[i].components];
		st[k].endianSwap = GX2_ENDIAN_SWAP_DEFAULT;
		k++;
	}
	size = GX2CalcFetchShaderSizeEx(k, GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
	p->fetch_mem = MEMAllocFromDefaultHeapEx(size, GX2_SHADER_PROGRAM_ALIGNMENT);
	if (!p->fetch_mem)
		return 0;
	GX2InitFetchShaderEx(&p->fetch, p->fetch_mem, k, st, GX2_FETCH_SHADER_TESSELLATION_NONE,
			     GX2_TESSELLATION_MODE_DISCRETE);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, p->fetch_mem, size);
	return 1;
}

gx_prog *gx_prog_create(const char *name, const char *vs, const char *fs, enum gx_layout layout,
			const char *const *samplers)
{
	static char info[4096];
	gx_prog *p = calloc(1, sizeof(*p));
	char *v = with_prelude(vs), *f = with_prelude(fs);
	OSTime t0 = OSGetSystemTime();
	unsigned i, j;
	int cached = 0;
	if (!p || !v || !f)
		goto fail;
	p->layout = layout;
	p->hash = gx_hash_sources(vs, fs);
	snprintf(p->name, sizeof(p->name), "%s", name);
	if (cache && cache->load && cache->load(p->hash, &p->vs, &p->ps)) {
		cached = 1;
		p->loaded_by = cache;
	}
	if (!cached) {
		info[0] = 0;
		if (CompileShaderPair(v, f, GLSL_COMPILE_BLOCK, &p->vs, &p->ps, info, sizeof(info),
				      GLSL_COMPILER_FLAG_NONE) == GLSL_SHADER_MODE_ERROR) {
			gx_log("gx: %s: CafeGLSL failed: %s", name, info);
			goto fail;
		}
		GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, p->vs->program, p->vs->size);
		GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, p->ps->program, p->ps->size);
		if (cache && cache->store)
			cache->store(p->hash, p->vs, p->ps);
	}
	free(v);
	free(f);
	v = f = NULL;
	p->vs_block = block_loc(p->vs->uniformBlockCount, p->vs->uniformBlocks);
	p->ps_block = block_loc(p->ps->uniformBlockCount, p->ps->uniformBlocks);
	for (i = 0; i < GX_MAX_SAMPLERS; i++)
		p->sampler[i] = -1;
	for (i = 0; samplers && samplers[i] && i < GX_MAX_SAMPLERS; i++)
		for (j = 0; j < p->ps->samplerVarCount; j++)
			if (!strcmp(p->ps->samplerVars[j].name, samplers[i]))
				p->sampler[i] = (int32_t)p->ps->samplerVars[j].location;
	if (!build_fetch(p))
		goto fail;
	gx_log("gx: program %s %s in %u us (hash %016llx, vs %u/ps %u bytes, block vs %d ps %d, samplers %d %d, "
	       "attribs %u, gpr vs %u ps %u)", name, cached ? "loaded" : "compiled",
	       (unsigned)OSTicksToMicroseconds(OSGetSystemTime() - t0), (unsigned long long)p->hash, p->vs->size,
	       p->ps->size, (int)p->vs_block, (int)p->ps_block, (int)p->sampler[0], (int)p->sampler[1],
	       p->vs->attribVarCount, p->vs->regs.sq_pgm_resources_vs & 0xFF, p->ps->regs.sq_pgm_resources_ps & 0xFF);
	return p;
fail:
	free(v);
	free(f);
	if (p) {
		free_shaders(p);
		free(p);
	}
	return NULL;
}

void gx_prog_destroy(gx_prog *p)
{
	if (!p)
		return;
	drain();
	if (cur_prog == p)
		cur_prog = NULL;
	free_shaders(p);
	MEMFreeToDefaultHeap(p->fetch_mem);
	free(p);
}

uint64_t gx_prog_hash(const gx_prog *p)
{
	return p->hash;
}

void gx_set_shader_cache(const gx_shader_cache *c)
{
	cache = c;
}

/* frontends reach the SD cache through a weak reference, which does not pull gx2_shcache.c out of the core
   archive: this one does */
void (*const gx_shcache_link)(const char *) = gx_shader_cache_dir;

static void bind_prog(gx_prog *p)
{
	GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);
	GX2SetFetchShader(&p->fetch);
	GX2SetVertexShader(p->vs);
	GX2SetPixelShader(p->ps);
}

void gx_use(gx_prog *p)
{
	unsigned i;
	cur_prog = p;
	if (!p)
		return;
	bind_prog(p);
	for (i = 0; i < GX_MAX_SAMPLERS; i++)
		bound[i] = NULL;
}

void gx_uniforms(const void *data, unsigned size)
{
	void *b;
	if (!cur_prog || (cur_prog->vs_block < 0 && cur_prog->ps_block < 0))
		return;
	b = stream_alloc((size + 15) & ~15u, GX2_UNIFORM_BLOCK_ALIGNMENT);
	copy_swapped32(b, data, size);
	GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK), b, size);
	if (cur_prog->vs_block >= 0)
		GX2SetVertexUniformBlock(cur_prog->vs_block, size, b);
	if (cur_prog->ps_block >= 0)
		GX2SetPixelUniformBlock(cur_prog->ps_block, size, b);
}

/* ---- vertices ---- */
void *gx_vtx_alloc(unsigned bytes)
{
	return stream_alloc(bytes, GX2_VERTEX_BUFFER_ALIGNMENT);
}

void gx_draw_triangles(const void *vtx, unsigned count)
{
	unsigned stride, size, i;
	if (!cur_prog || !cur_target)
		return;
	stride = gx_layout_stride(cur_prog->layout);
	size = count * stride;
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, (void *)vtx, size);
	GX2SetAttribBuffer(0, size, stride, vtx);
	GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, count, 0, 1);
	for (i = 0; i < GX_MAX_SAMPLERS; i++)
		if (bound[i])
			bound[i]->used = epoch;
	cur_target->rendered = 1;
}

/* ---- read-back ----
 * The render target is tiled: a GPU copy (whole surface; Cemu skips partial GX2CopySurfaceEx rectangles) into a linear
 * surface of the same size, then GX2DrawDone, then drop the CPU's stale cache lines (as Citra's Surface::Download). */
/* one linear surface per size, kept: freeing and reallocating one per call fragmented the heap (CafeGLSL then crashed
   compiling a program, Cemu runs a1/a2) and handed Cemu new textures at reused addresses */
#define RB_N 6
static GX2Surface rbs[RB_N];

int gx_readback(gx_tex *rt, void *dst, unsigned pitch)
{
	GX2Surface *s = &rt->tex.surface, *r = NULL;
	unsigned bpp = rt->fmt == GX_R8 ? 1 : 4, row, i;
	if (!(rt->flags & GX_TEX_TARGET))
		return 0;
	for (i = 0; i < RB_N && !r; i++)
		if (rbs[i].image && rbs[i].width == s->width && rbs[i].height == s->height && rbs[i].format == s->format)
			r = &rbs[i];
	for (i = 0; i < RB_N && !r; i++)
		if (!rbs[i].image)
			r = &rbs[i];
	if (!r)
		return 0;
#define rb (*r)
	if (!rb.image) {
		memset(&rb, 0, sizeof(rb));
		rb.dim = GX2_SURFACE_DIM_TEXTURE_2D;
		rb.width = s->width;
		rb.height = s->height;
		rb.depth = 1;
		rb.mipLevels = 1;
		rb.format = s->format;
		rb.aa = GX2_AA_MODE1X;
		rb.use = GX2_SURFACE_USE_TEXTURE;
		rb.tileMode = GX2_TILE_MODE_LINEAR_ALIGNED;
		GX2CalcSurfaceSizeAndAlignment(&rb);
		rb.image = MEMAllocFromDefaultHeapEx(rb.imageSize, rb.alignment);
		if (!rb.image)
			return 0;
		memset(rb.image, 0, rb.imageSize);
		DCFlushRange(rb.image, rb.imageSize);
	}
	GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, s->image, s->imageSize);
	rt->rendered = 0;
	GX2CopySurface(s, 0, 0, &rb, 0, 0);
	drain();
	DCInvalidateRange(rb.image, rb.imageSize);
	for (row = 0; row < s->height; row++)
		memcpy((uint8_t *)dst + row * pitch, (uint8_t *)rb.image + row * rb.pitch * bpp, s->width * bpp);
#undef rb
	return 1;
}

/* ---- present: rt scaled to fit (aspect kept) on the TV and the GamePad ----
 * The picture is drawn with the ordinary gx path into our own TV-size and GamePad-size targets, which are then copied
 * to the scan buffers (GX2CopyColorBufferToScanBuffer) inside a WHBGfx frame. Drawing straight into WHBGfx's colour
 * buffers (as the Yabause Wii U port does with GFD shaders) showed only the clear in Cemu. */
static const char present_vs[] =
	"layout(location = 0) in vec2 a_pos;\n"
	"layout(location = 1) in vec2 a_uv;\n"
	"layout(std140, binding = 0) uniform gx_ublock { vec4 u_size; };\n"
	"out vec2 v_uv;\n"
	"void main() { v_uv = a_uv; gl_Position = gx_position(a_pos, u_size.xy); }\n";
static const char present_fs[] =
	"in vec2 v_uv;\n"
	"layout(binding = 0) uniform sampler2D u_src;\n"
	"layout(location = 0) out vec4 o_color;\n"
	"void main() { o_color = vec4(texture(u_src, v_uv).rgb, 1.0); }\n";
static gx_prog *present_prog;
static gx_tex *screen[2];	/* TV, GamePad */

static void present_draw(gx_tex *dst, gx_tex *rt)
{
	float W = (float)dst->tex.surface.width, H = (float)dst->tex.surface.height, w, h, x0, y0, u[4], *v;
	gx_set_target(dst);
	gx_blend(GX_BLEND_NONE);
	gx_clear(16 / 255.0f, 16 / 255.0f, 16 / 255.0f, 1.0f);
	if (!rt || !present_prog)
		return;
	w = W;
	h = W * rt->tex.surface.height / rt->tex.surface.width;
	if (h > H) {
		h = H;
		w = H * rt->tex.surface.width / rt->tex.surface.height;
	}
	if (present_scale == 2) {	/* the largest whole multiple that fits */
		float k = (float)(int)(w / rt->tex.surface.width);
		if (k >= 1.0f) {
			w = k * rt->tex.surface.width;
			h = k * rt->tex.surface.height;
		}
	}
	x0 = (float)(int)((W - w) / 2);
	y0 = (float)(int)((H - h) / 2);
	gx_use(present_prog);
	gx_bind_tex(0, rt);
	if (present_scale == 1 && cur_prog && cur_prog->sampler[0] >= 0)
		GX2SetPixelSampler(&sampler_linear, cur_prog->sampler[0]);
	u[0] = W;
	u[1] = H;
	u[2] = u[3] = 0;
	gx_uniforms(u, sizeof(u));
	v = gx_vtx_alloc(6 * 16);
	{
		const float q[24] = { x0, y0, 0, 0,  x0 + w, y0, 1, 0,  x0 + w, y0 + h, 1, 1,
				      x0, y0, 0, 0,  x0 + w, y0 + h, 1, 1,  x0, y0 + h, 0, 1 };
		memcpy(v, q, sizeof(q));
	}
	gx_draw_triangles(v, 6);
	/* the scan-buffer copy reads memory: flush the colour buffer */
	GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, dst->tex.surface.image, dst->tex.surface.imageSize);
	dst->rendered = 0;
}

void gx_present(gx_tex *rt)
{
	static const char *const samplers[] = { "u_src", NULL };
	gx_tex *keep = cur_target;
	int i, svp[4], ssc[4];
	if (!up)
		return;
	if (!present_prog)
		present_prog = gx_prog_create("gx_present", present_vs, present_fs, GX_VL_P2T2, samplers);
	for (i = 0; i < 2; i++) {
		GX2ColorBuffer *cb = i ? WHBGfxGetDRCColourBuffer() : WHBGfxGetTVColourBuffer();
		if (!screen[i])
			screen[i] = gx_tex_create(cb->surface.width, cb->surface.height, GX_RGBA8, GX_TEX_TARGET);
		if (!screen[i])
			return;
	}
	memcpy(svp, vp, sizeof(vp));
	memcpy(ssc, sc, sizeof(sc));
	WHBGfxBeginRender();	/* waits for the previous swap */
	GX2SetContextState(ctx);
	/* both pictures first, then both copies: a scan-buffer copy changes the GPU state behind gx's back (bound
	   program, target), so a GamePad picture drawn after the TV copy came out as the clear only (black GamePad on
	   the console; Cemu showed nothing wrong and our Cemu runs capture the TV only) */
	for (i = 0; i < 2; i++)
		present_draw(screen[i], rt);
	for (i = 0; i < 2; i++)
		GX2CopyColorBufferToScanBuffer(&screen[i]->cb, i ? GX2_SCAN_TARGET_DRC : GX2_SCAN_TARGET_TV);
	WHBGfxFinishRender();
	/* back to the caller's target, viewport and scissor */
	GX2SetContextState(ctx);
	if (keep) {
		cur_target = keep;
		GX2SetColorBuffer(&keep->cb, GX2_RENDER_TARGET_0);
	}
	gx_viewport(svp[0], svp[1], svp[2], svp[3]);
	gx_scissor(ssc[0], ssc[1], ssc[2], ssc[3]);
	cur_prog = NULL;
	if (present_sync)	/* A/B: the next frame starts on an idle GPU (rules out in-flight hazards) */
		drain();
}
