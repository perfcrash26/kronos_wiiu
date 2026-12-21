/* gxcore gx (gx.h) on GX2, from Kronos gx_gx2.c. Differences: one fenced stream (stream.h) instead of GX2DrawDone at
 * every wrap; programs from offline .gsh first (run-time compiler only in dev / diag builds); guest-registered vertex
 * layouts; non-blocking present; wrapped GX2 surfaces; no Saturn debug switches. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <coreinit/cache.h>
#include <coreinit/memdefaultheap.h>
#include <gx2/clear.h>
#include <gx2/draw.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/state.h>
#include <gx2/utils.h>
#include "gxcore/clock.h"
#include "gxcore/device.h"
#include "gxcore/gx2.h"
#include "gxcore/log.h"
#include "gxcore/prelude.h"
#include "gxcore/stream.h"
#include "internal.h"

struct gxc_tex {
	GX2Texture tex;
	GX2ColorBuffer cb;
	enum gxc_format fmt;
	unsigned flags;
	int rendered;		/* drawn to since the last colour-buffer flush (flush before sampling / reading) */
	int sampled;		/* sampled by a draw since its last upload */
	int wrapped;		/* caller-owned memory */
};

struct gxc_prog {
	gxc_gx2_program g;
	int layout;
	int32_t vs_block, ps_block;
	int32_t sampler[GXC_MAX_SAMPLERS];
};

static gxc_stream stream;
static int stream_up;
static gxc_prog *cur_prog;
static gxc_tex *cur_target;
static gxc_tex *bound[GXC_MAX_SAMPLERS];
static int vp[4], sc[4];
static gxc_gx_stats st;

#define STREAM_BYTES (4u << 20)
#define STREAM_SEGMENTS 8

struct gxc_stream *gxc_gx_stream(void)
{
	if (!stream_up) {
		if (!gxc_stream_init(&stream, NULL, STREAM_BYTES, STREAM_SEGMENTS, NULL)) {
			gxc_log("gxc gx: no memory for the stream");
			return NULL;
		}
		stream_up = 1;
	}
	return &stream;
}

gxc_gx_stats gxc_gx_stats_get(void)
{
	return st;
}

/* ---- textures ---- */
gxc_tex *gxc_tex_create(unsigned w, unsigned h, enum gxc_format fmt, unsigned flags)
{
	gxc_tex *t = (gxc_tex *)calloc(1, sizeof(*t));
	GX2SurfaceFormat f = fmt == GXC_R8 ? GX2_SURFACE_FORMAT_UNORM_R8 : GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
	if (!t)
		return NULL;
	t->fmt = fmt;
	t->flags = flags;
	/* targets tiled (GPU speed; read back by a GPU copy into a linear surface), textures linear (CPU upload by rows) */
	if (flags & GXC_TEX_TARGET) {
		gxc_gx2_color_init(&t->cb, f, w, h, GX2_TILE_MODE_DEFAULT, 1, NULL);
		if (!gxc_gx2_surface_alloc(&t->cb.surface)) {
			free(t);
			return NULL;
		}
		gxc_gx2_texture_of(&t->tex, &t->cb);
	} else {
		gxc_gx2_texture_init(&t->tex, f, w, h, GX2_TILE_MODE_LINEAR_ALIGNED, NULL);
		if (!gxc_gx2_surface_alloc(&t->tex.surface)) {
			free(t);
			return NULL;
		}
	}
	return t;
}

gxc_tex *gxc_tex_wrap_gx2(const GX2Texture *tx, const GX2ColorBuffer *cb)
{
	gxc_tex *t = (gxc_tex *)calloc(1, sizeof(*t));
	if (!t)
		return NULL;
	t->wrapped = 1;
	if (cb) {
		t->cb = *cb;
		t->flags = GXC_TEX_TARGET;
	}
	if (tx)
		t->tex = *tx;
	else if (cb)
		gxc_gx2_texture_of(&t->tex, cb);
	t->fmt = t->tex.surface.format == GX2_SURFACE_FORMAT_UNORM_R8 ? GXC_R8 : GXC_RGBA8;
	return t;
}

const GX2Texture *gxc_tex_gx2_texture(const gxc_tex *t) { return &t->tex; }
GX2ColorBuffer *gxc_tex_gx2_color(gxc_tex *t) { return (t->flags & GXC_TEX_TARGET) ? &t->cb : NULL; }
void gxc_tex_mark_rendered(gxc_tex *t) { t->rendered = 1; }

void gxc_tex_destroy(gxc_tex *t)
{
	int i;
	if (!t)
		return;
	if (cur_target == t)
		cur_target = NULL;
	for (i = 0; i < GXC_MAX_SAMPLERS; i++)
		if (bound[i] == t)
			bound[i] = NULL;
	if (!t->wrapped) {
		GX2DrawDone();	/* the GPU may still reference it */
		MEMFreeToDefaultHeap(t->tex.surface.image);
	}
	free(t);
}

unsigned gxc_tex_width(const gxc_tex *t) { return t->tex.surface.width; }
unsigned gxc_tex_height(const gxc_tex *t) { return t->tex.surface.height; }

void gxc_tex_upload(gxc_tex *t, unsigned x, unsigned y, unsigned w, unsigned h, const void *data, unsigned pitch)
{
	unsigned bpp = t->fmt == GXC_R8 ? 1 : 4, row;
	uint8_t *img = (uint8_t *)t->tex.surface.image;
	unsigned spitch = t->tex.surface.pitch * bpp;	/* surface pitch is in texels */
	if (t->flags & GXC_TEX_TARGET)
		return;
	if (t->sampled) {	/* a queued draw may still read the old texels */
		gxc_fence_wait(gxc_fence_submit());
		t->sampled = 0;
		st.upload_waits++;
	}
	for (row = 0; row < h; row++)
		memcpy(img + (y + row) * spitch + x * bpp, (const uint8_t *)data + row * pitch, w * bpp);
	DCFlushRange(img + y * spitch, h * spitch);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, img + y * spitch, h * spitch);
	st.uploads++;
}

static void flush_rendered(gxc_tex *t)
{
	if (t->rendered) {
		GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE), t->tex.surface.image,
			      t->tex.surface.imageSize);
		t->rendered = 0;
		st.rt_flushes++;
	}
}

static void bind(unsigned slot, gxc_tex *t, int linear)
{
	if (slot >= GXC_MAX_SAMPLERS)
		return;
	bound[slot] = t;
	if (!t || !cur_prog || cur_prog->sampler[slot] < 0)
		return;
	flush_rendered(t);
	GX2SetPixelTexture(&t->tex, (uint32_t)cur_prog->sampler[slot]);
	GX2SetPixelSampler(gxc_gx2_sampler(linear ? GXC_SAMPLER_LINEAR : GXC_SAMPLER_NEAREST), (uint32_t)cur_prog->sampler[slot]);
}

void gxc_bind_tex(unsigned slot, gxc_tex *t) { bind(slot, t, 0); }
void gxc_bind_tex_linear(unsigned slot, gxc_tex *t) { bind(slot, t, 1); }

/* ---- targets ---- */
void gxc_set_target(gxc_tex *rt)
{
	cur_target = rt;
	GX2SetColorBuffer(&rt->cb, GX2_RENDER_TARGET_0);
	gxc_viewport(0, 0, (int)rt->cb.surface.width, (int)rt->cb.surface.height);
	gxc_scissor(0, 0, (int)rt->cb.surface.width, (int)rt->cb.surface.height);
}

void gxc_viewport(int x, int y, int w, int h)
{
	vp[0] = x; vp[1] = y; vp[2] = w; vp[3] = h;
	GX2SetViewport((float)x, (float)y, (float)w, (float)h, 0.0f, 1.0f);
}

void gxc_scissor(int x, int y, int w, int h)
{
	sc[0] = x; sc[1] = y; sc[2] = w; sc[3] = h;
	GX2SetScissor((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h);
}

void gxc_clear(float r, float g, float b, float a)
{
	if (!cur_target)
		return;
	GX2ClearColor(&cur_target->cb, r, g, b, a);	/* draws with its own state: put ours back (as WHBGfxClearColor) */
	gxc_device_bind_context();
	cur_target->rendered = 1;
}

void gxc_blend(enum gxc_blend mode)
{
	GX2BlendMode s = GX2_BLEND_MODE_ONE, d = GX2_BLEND_MODE_ZERO;
	switch (mode) {
	case GXC_BLEND_NONE:
		GX2SetColorControl(GX2_LOGIC_OP_COPY, 0, FALSE, TRUE);
		return;
	case GXC_BLEND_ALPHA:
		s = GX2_BLEND_MODE_SRC_ALPHA;
		d = GX2_BLEND_MODE_INV_SRC_ALPHA;
		break;
	case GXC_BLEND_ADD:
		s = d = GX2_BLEND_MODE_ONE;
		break;
	case GXC_BLEND_HALF:
		GX2SetBlendConstantColor(0.0f, 0.0f, 0.0f, 0.5f);
		s = d = GX2_BLEND_MODE_CONSTANT_ALPHA;
		break;
	}
	GX2SetBlendControl(GX2_RENDER_TARGET_0, s, d, GX2_BLEND_COMBINE_MODE_ADD, TRUE, s, d, GX2_BLEND_COMBINE_MODE_ADD);
	GX2SetColorControl(GX2_LOGIC_OP_COPY, 1, FALSE, TRUE);
}

/* ---- programs ---- */
static char *with_prelude(const char *src)
{
	const char *pre = gxc_prelude();
	size_t a = strlen(pre), b = strlen(src);
	char *s = (char *)malloc(a + b + 1);
	if (s) {
		memcpy(s, pre, a);
		memcpy(s + a, src, b + 1);
	}
	return s;
}

gxc_prog *gxc_prog_create(const gxc_prog_desc *d)
{
	gxc_prog *p = (gxc_prog *)calloc(1, sizeof(*p));
	gxc_gx2_attr at[GXC_MAX_ATTRS];
	const gxc_attr *la;
	unsigned n, i, j;
	int ok;
	if (!p)
		return NULL;
	p->layout = d->layout;
	if (d->gsh) {
		ok = gxc_gx2_program_load_gsh(&p->g, d->name, d->gsh, d->gsh_index, GX2_SHADER_MODE_UNIFORM_BLOCK);
	} else if (d->vs && d->fs) {
		char *v = with_prelude(d->vs), *f = with_prelude(d->fs);
		ok = v && f && gxc_gx2_program_compile(&p->g, d->name, v, f, GX2_SHADER_MODE_UNIFORM_BLOCK);
		free(v);
		free(f);
	} else {
		gxc_log("gxc program %s: neither .gsh nor sources", d->name ? d->name : "");
		ok = 0;
	}
	if (!ok) {
		free(p);
		return NULL;
	}
	n = gxc_layout_attrs(d->layout, &la);
	for (i = 0; i < n; i++) {
		static const GX2AttribFormat f32[5] = { GX2_ATTRIB_FORMAT_FLOAT_32, GX2_ATTRIB_FORMAT_FLOAT_32, GX2_ATTRIB_FORMAT_FLOAT_32_32,
							GX2_ATTRIB_FORMAT_FLOAT_32_32_32, GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32 };
		memset(&at[i], 0, sizeof(at[i]));
		at[i].name = la[i].name;
		at[i].offset = la[i].offset;
		at[i].format = la[i].type == GXC_ATTR_UNORM8 ? GX2_ATTRIB_FORMAT_UNORM_8_8_8_8 : f32[la[i].components >= 1 && la[i].components <= 4 ? la[i].components : 4];
		at[i].swap = la[i].type == GXC_ATTR_UNORM8 ? GX2_ENDIAN_SWAP_NONE : GX2_ENDIAN_SWAP_DEFAULT;
	}
	if (!gxc_gx2_program_build_fetch(&p->g, at, n)) {
		gxc_gx2_program_free(&p->g);
		free(p);
		return NULL;
	}
	p->vs_block = gxc_gx2_block_location(&p->g, GXC_VS, "gx_ublock");
	p->ps_block = gxc_gx2_block_location(&p->g, GXC_PS, "gx_ublock");
	for (i = 0; i < GXC_MAX_SAMPLERS; i++)
		p->sampler[i] = -1;
	for (i = 0; d->samplers && d->samplers[i] && i < GXC_MAX_SAMPLERS; i++)
		p->sampler[i] = gxc_gx2_sampler_location(&p->g, GXC_PS, d->samplers[i]);
	j = 0;
	for (i = 0; i < GXC_MAX_SAMPLERS; i++)
		j += p->sampler[i] >= 0;
	gxc_log("gxc program %s: %s, vs %u / ps %u bytes, block vs %d ps %d, samplers %u, attribs %u", p->g.name,
		d->gsh ? "gsh" : "compiled", (unsigned)p->g.vs->size, (unsigned)p->g.ps->size, (int)p->vs_block, (int)p->ps_block, j,
		(unsigned)p->g.vs->attribVarCount);
	return p;
}

void gxc_prog_destroy(gxc_prog *p)
{
	if (!p)
		return;
	if (cur_prog == p)
		cur_prog = NULL;
	gxc_gx2_program_free(&p->g);
	free(p);
}

const char *gxc_prog_name(const gxc_prog *p) { return p->g.name; }
const gxc_gx2_program *gxc_prog_gx2(const gxc_prog *p) { return &p->g; }

void gxc_use(gxc_prog *p)
{
	unsigned i;
	cur_prog = p;
	for (i = 0; i < GXC_MAX_SAMPLERS; i++)
		bound[i] = NULL;
	if (p)
		gxc_gx2_program_use(&p->g);
}

void gxc_uniforms(const void *data, unsigned size)
{
	void *b;
	if (!cur_prog || (cur_prog->vs_block < 0 && cur_prog->ps_block < 0) || !gxc_gx_stream())
		return;
	b = gxc_stream_put_swapped32(&stream, data, size);
	if (!b)
		return;
	size = (size + 15) & ~15u;
	if (cur_prog->vs_block >= 0)
		GX2SetVertexUniformBlock((uint32_t)cur_prog->vs_block, size, b);
	if (cur_prog->ps_block >= 0)
		GX2SetPixelUniformBlock((uint32_t)cur_prog->ps_block, size, b);
}

/* ---- vertices ---- */
void *gxc_vtx_alloc(unsigned bytes)
{
	return gxc_gx_stream() ? gxc_stream_alloc(&stream, bytes, GX2_VERTEX_BUFFER_ALIGNMENT) : NULL;
}

void gxc_draw_triangles(const void *vtx, unsigned count)
{
	unsigned stride, size, i;
	if (!cur_prog || !cur_target || !vtx)
		return;
	stride = gxc_layout_stride(cur_prog->layout);
	size = count * stride;
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, (void *)vtx, size);
	GX2SetAttribBuffer(0, size, stride, vtx);
	GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, count, 0, 1);
	for (i = 0; i < GXC_MAX_SAMPLERS; i++)
		if (bound[i])
			bound[i]->sampled = 1;
	cur_target->rendered = 1;
	st.draws++;
}

/* ---- read-back: whole tiled target -> a linear surface by a GPU copy, drain, drop stale CPU lines. One linear
 * surface per size, kept: freeing one per call fragmented the heap and handed Cemu new textures at reused addresses
 * (Kronos). ---- */
#define RB_N 6
static GX2Surface rbs[RB_N];

int gxc_readback(gxc_tex *rt, void *dst, unsigned pitch)
{
	GX2Surface *s = &rt->cb.surface, *r = NULL;
	unsigned bpp = rt->fmt == GXC_R8 ? 1 : 4, row, i;
	if (!(rt->flags & GXC_TEX_TARGET))
		return 0;
	if (s->tileMode == GX2_TILE_MODE_LINEAR_ALIGNED) {	/* in place */
		GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, s->image, s->imageSize);
		rt->rendered = 0;
		gxc_gx2_readback_linear(s->image, s->imageSize);
		for (row = 0; row < s->height; row++)
			memcpy((uint8_t *)dst + row * pitch, (uint8_t *)s->image + row * s->pitch * bpp, s->width * bpp);
		st.readbacks++;
		return 1;
	}
	for (i = 0; i < RB_N && !r; i++)
		if (rbs[i].image && rbs[i].width == s->width && rbs[i].height == s->height && rbs[i].format == s->format)
			r = &rbs[i];
	for (i = 0; i < RB_N && !r; i++)
		if (!rbs[i].image)
			r = &rbs[i];
	if (!r)
		return 0;
	if (!r->image) {
		GX2Texture tmp;
		gxc_gx2_texture_init(&tmp, s->format, s->width, s->height, GX2_TILE_MODE_LINEAR_ALIGNED, NULL);
		*r = tmp.surface;
		if (!gxc_gx2_surface_alloc(r))
			return 0;
	}
	GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, s->image, s->imageSize);
	rt->rendered = 0;
	GX2CopySurface(s, 0, 0, r, 0, 0);
	GX2DrawDone();
	DCInvalidateRange(r->image, r->imageSize);
	for (row = 0; row < s->height; row++)
		memcpy((uint8_t *)dst + row * pitch, (uint8_t *)r->image + row * r->pitch * bpp, s->width * bpp);
	st.readbacks++;
	return 1;
}

/* ---- for present.c: the caller's target state around a present, the stats ---- */
void gxc_internal_target_save(gxc_internal_target *s)
{
	s->target = cur_target;
	memcpy(s->vp, vp, sizeof(vp));
	memcpy(s->sc, sc, sizeof(sc));
}

void gxc_internal_target_restore(const gxc_internal_target *s)
{
	cur_target = s->target;
	if (cur_target)
		GX2SetColorBuffer(&cur_target->cb, GX2_RENDER_TARGET_0);
	gxc_viewport(s->vp[0], s->vp[1], s->vp[2], s->vp[3]);
	gxc_scissor(s->sc[0], s->sc[1], s->sc[2], s->sc[3]);
	cur_prog = NULL;
}

gxc_gx_stats *gxc_internal_stats(void) { return &st; }
void gxc_internal_count_copy(void) { st.copies++; }

/* the copy program (gx_copy.c) */
static gxc_prog *copy_prog;
gxc_prog *gxc_internal_copy_prog(void)
{
	if (!copy_prog) {
		static const char *const samplers[] = { "u_src", NULL };
		gxc_prog_desc d;
		memset(&d, 0, sizeof(d));
		d.name = "gxc_copy";
		d.vs = gxc_shader_copy_vs;
		d.fs = gxc_shader_copy_fs;
		d.gsh = gxc_copy_gsh;
		d.layout = GXC_VL_P2;
		d.samplers = samplers;
		copy_prog = gxc_prog_create(&d);
	}
	return copy_prog;
}

void gxc_internal_shutdown(void)
{
	if (copy_prog)
		gxc_prog_destroy(copy_prog);
	gxc_internal_present_shutdown();
	copy_prog = NULL;
}
