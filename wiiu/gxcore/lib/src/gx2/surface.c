/* gxcore GX2 surfaces (gx2.h): descriptors, the component-map table, allocation, linear read-back. From the PSP native
 * renderer (InitTex, ColourBuffer, DepthBuffer), gxlab lab::Target and Kronos gx_tex_create. */
#include <string.h>
#include <coreinit/cache.h>
#include <coreinit/memdefaultheap.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include "gxcore/gx2.h"

uint32_t gxc_gx2_compmap(GX2SurfaceFormat f)
{
	switch (f) {
	case GX2_SURFACE_FORMAT_UNORM_R8:
	case GX2_SURFACE_FORMAT_UINT_R8:
	case GX2_SURFACE_FORMAT_UINT_R32:
	case GX2_SURFACE_FORMAT_FLOAT_R32:
	case GX2_SURFACE_FORMAT_UNORM_R16:
		return 0x00040405;	/* (r, 0, 0, 1) as GL; selectors 0-3 = x y z w, 4 = 0, 5 = 1 */
	case GX2_SURFACE_FORMAT_UNORM_R5_G6_B5:
		return 0x00010205;	/* A = 1: with the default the console returns zeros (k1check) */
	default:
		return 0x00010203;
	}
}

static void surface_2d(GX2Surface *s, GX2SurfaceFormat f, uint32_t w, uint32_t h, GX2TileMode tile, GX2SurfaceUse use)
{
	memset(s, 0, sizeof(*s));
	s->dim = GX2_SURFACE_DIM_TEXTURE_2D;
	s->width = w;
	s->height = h;
	s->depth = 1;
	s->mipLevels = 1;
	s->format = f;
	s->aa = GX2_AA_MODE1X;
	s->use = use;
	s->tileMode = tile;
	GX2CalcSurfaceSizeAndAlignment(s);
}

void gxc_gx2_texture_init(GX2Texture *t, GX2SurfaceFormat f, uint32_t w, uint32_t h, GX2TileMode tile, void *image)
{
	gxc_gx2_texture_init_map(t, f, w, h, tile, image, gxc_gx2_compmap(f));
}

void gxc_gx2_texture_init_map(GX2Texture *t, GX2SurfaceFormat f, uint32_t w, uint32_t h, GX2TileMode tile, void *image,
			      uint32_t compmap)
{
	memset(t, 0, sizeof(*t));
	surface_2d(&t->surface, f, w, h, tile, GX2_SURFACE_USE_TEXTURE);
	t->viewFirstMip = 0;
	t->viewNumMips = 1;
	t->viewFirstSlice = 0;
	t->viewNumSlices = 1;
	t->compMap = compmap;
	GX2InitTextureRegs(t);
	t->surface.image = image;
}

void gxc_gx2_color_init(GX2ColorBuffer *cb, GX2SurfaceFormat f, uint32_t w, uint32_t h, GX2TileMode tile, int texture_too,
			void *image)
{
	memset(cb, 0, sizeof(*cb));
	surface_2d(&cb->surface, f, w, h, tile,
		   texture_too ? (GX2SurfaceUse)(GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER) : GX2_SURFACE_USE_COLOR_BUFFER);
	cb->viewMip = 0;
	cb->viewFirstSlice = 0;
	cb->viewNumSlices = 1;
	GX2InitColorBufferRegs(cb);
	cb->surface.image = image;
}

void gxc_gx2_depth_init(GX2DepthBuffer *db, GX2SurfaceFormat f, uint32_t w, uint32_t h, float clear_value, void *image)
{
	memset(db, 0, sizeof(*db));
	surface_2d(&db->surface, f, w, h, GX2_TILE_MODE_DEFAULT, GX2_SURFACE_USE_DEPTH_BUFFER);
	db->viewMip = 0;
	db->viewFirstSlice = 0;
	db->viewNumSlices = 1;
	db->depthClear = clear_value;
	GX2InitDepthBufferRegs(db);
	db->surface.image = image;
}

void *gxc_gx2_surface_alloc(GX2Surface *s)
{
	void *p = MEMAllocFromDefaultHeapEx(s->imageSize, s->alignment);
	if (!p)
		return NULL;
	memset(p, 0, s->imageSize);	/* GX2 memory is not zeroed */
	DCFlushRange(p, s->imageSize);
	GX2Invalidate(GX2_INVALIDATE_MODE_CPU, p, s->imageSize);
	s->image = p;
	return p;
}

void gxc_gx2_surface_free(GX2Surface *s)
{
	if (s->image)
		MEMFreeToDefaultHeap(s->image);
	s->image = NULL;
}

void gxc_gx2_texture_of(GX2Texture *t, const GX2ColorBuffer *cb)
{
	memset(t, 0, sizeof(*t));
	t->surface = cb->surface;
	t->surface.use = GX2_SURFACE_USE_TEXTURE;
	t->viewFirstMip = 0;
	t->viewNumMips = 1;
	t->viewFirstSlice = 0;
	t->viewNumSlices = 1;
	t->compMap = gxc_gx2_compmap(cb->surface.format);
	GX2InitTextureRegs(t);
}

void gxc_gx2_readback_linear(void *image, uint32_t bytes)
{
	GX2DrawDone();
	DCInvalidateRange(image, bytes);
}
