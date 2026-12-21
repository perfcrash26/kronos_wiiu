/* gxcore stream (stream.h): per-segment fenced ring. The bookkeeping is back-end free (x86 unit tested with fake
 * fences); the GX2 fences are in src/gx2/fence.c. */
#include <stdlib.h>
#include <string.h>
#include "gxcore/clock.h"
#include "gxcore/log.h"
#include "gxcore/stream.h"
#include "gxcore/swap.h"
#ifdef GXC_BACKEND_GX2
#include <coreinit/memdefaultheap.h>
#include <gx2/mem.h>
#endif

int gxc_stream_init(gxc_stream *s, void *mem, uint32_t bytes, uint32_t segments, const gxc_fence_ops *ops)
{
	memset(s, 0, sizeof(*s));
	if (segments < 3 || segments > GXC_STREAM_MAX_SEGMENTS)
		return 0;
	s->seg_bytes = bytes / segments & ~255u;
	if (!s->seg_bytes)
		return 0;
	s->segments = segments;
	s->size = s->seg_bytes * segments;
	if (!mem) {
#ifdef GXC_BACKEND_GX2
		mem = MEMAllocFromDefaultHeapEx(s->size, 256);
#else
		if (posix_memalign(&mem, 256, s->size))
			mem = NULL;
#endif
		if (!mem)
			return 0;
		s->owns = 1;
	}
	s->base = (uint8_t *)mem;
	s->ops = ops ? *ops : *gxc_fence_default_ops();
	s->touched = 1;	/* segment 0 is the first one in use */
	return 1;
}

void gxc_stream_free(gxc_stream *s)
{
	if (s->owns && s->base) {
		if (s->ops.submit && s->ops.wait)	/* the GPU may still read it */
			s->ops.wait(s->ops.ctx, s->ops.submit(s->ops.ctx));
#ifdef GXC_BACKEND_GX2
		MEMFreeToDefaultHeap(s->base);
#else
		free(s->base);
#endif
	}
	memset(s, 0, sizeof(*s));
}

/* enter segment j: guard segment j - 2 with a fence over everything issued so far, then wait for j's own guard */
static void enter(gxc_stream *s, uint32_t j)
{
	uint32_t g = (j + s->segments - 2) % s->segments;
	s->st.segments_entered++;
	if (s->ops.submit && (s->touched >> g & 1))	/* a segment not used yet needs no guard */
		s->guard[g] = s->ops.submit(s->ops.ctx);
	if (s->guard[j] && s->ops.done && !s->ops.done(s->ops.ctx, s->guard[j])) {
		uint64_t t0 = gxc_now_us();
		s->st.waits++;
		if (s->ops.wait)
			s->ops.wait(s->ops.ctx, s->guard[j]);
		s->st.wait_us += gxc_now_us() - t0;
	}
	s->guard[j] = 0;
	s->touched |= 1ull << j;
	s->seg = j;
}

void *gxc_stream_alloc(gxc_stream *s, uint32_t bytes, uint32_t align)
{
	uint32_t start, last;
	if (!align)
		align = 1;
	if (bytes > s->seg_bytes || align > 256) {
		s->st.too_big++;
		if (s->st.too_big == 1)
			gxc_log("gxc stream: %u bytes > segment %u (or align %u > 256): refused", bytes, s->seg_bytes, align);
		return NULL;
	}
	if (!bytes)
		bytes = 1;
	start = (s->pos + align - 1) & ~(align - 1);
	if (start + bytes > s->size) {	/* wrap: the tail of the last segment stays unused this lap */
		start = 0;
		s->st.laps++;
		enter(s, 0);
	}
	last = (start + bytes - 1) / s->seg_bytes;
	while (s->seg != last)	/* forward through each segment the allocation reaches (at most two) */
		enter(s, (s->seg + 1) % s->segments);
	s->pos = start + bytes;
	s->st.allocs++;
	s->st.bytes += bytes;
	return s->base + start;
}

void *gxc_stream_put_swapped32(gxc_stream *s, const void *src, uint32_t bytes)
{
	uint32_t padded = (bytes + 15) & ~15u;
	uint8_t *p = (uint8_t *)gxc_stream_alloc(s, padded, 256);	/* GX2_UNIFORM_BLOCK_ALIGNMENT */
	if (!p)
		return NULL;
	gxc_copy_swap32(p, src, bytes & ~3u);
	if (padded > (bytes & ~3u))
		memset(p + (bytes & ~3u), 0, padded - (bytes & ~3u));
#ifdef GXC_BACKEND_GX2
	GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK), p, padded);
#endif
	return p;
}

#if !defined(GXC_BACKEND_GX2)
static const gxc_fence_ops no_fences = { NULL, NULL, NULL, NULL };
const gxc_fence_ops *gxc_fence_default_ops(void) { return &no_fences; }
gxc_fence gxc_fence_submit(void) { return 0; }
int gxc_fence_done(gxc_fence f) { (void)f; return 1; }
void gxc_fence_wait(gxc_fence f) { (void)f; }
#endif
