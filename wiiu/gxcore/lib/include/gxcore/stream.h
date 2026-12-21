/* gxcore stream: a ring for per-draw GPU data (vertices, uniform blocks, palettes, index expansions) that waits on GPU
 * fences per segment instead of GX2DrawDone at every wrap (I6).
 *
 * The ring is cut into `segments` equal parts. Entering segment j (moving forward or wrapping) submits a fence that
 * guards segment j - 2 (it covers every command issued so far), then waits only if segment j's own guard, taken one lap
 * ago, has not retired. The address keeps advancing across frames, so data never lands at an address the GPU (or
 * Cemu's texture cache, docs/gx2-facts.md) saw a moment ago.
 *
 * Contract:
 * - the GPU owner thread only.
 * - an allocation is at most one segment; issue the commands that read it before allocating another segment's worth
 *   after it (one draw's data at a time is always fine). Larger requests return NULL.
 * - the caller writes the bytes and makes them visible to the GPU (gxc_stream_put_swapped32 does it for uniform
 *   blocks; on GX2 otherwise DCFlushRange / GX2Invalidate(CPU_*)).
 * - fences: GX2 back-end = GX2Flush + GX2GetLastSubmittedTimeStamp / GX2GetRetiredTimeStamp / GX2WaitTimeStamp; other
 *   back-ends have none (the GL twin copies data at each draw). Tests may pass their own ops.
 * - not while recording a display list (GX2BeginDisplayList): entering a segment calls GX2Flush. Untested; avoid. */
#ifndef GXCORE_STREAM_H
#define GXCORE_STREAM_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t gxc_fence;	/* 0 = none */

typedef struct gxc_fence_ops {
	gxc_fence (*submit)(void *ctx);		/* submit queued commands, return a fence covering them */
	int (*done)(void *ctx, gxc_fence f);
	void (*wait)(void *ctx, gxc_fence f);
	void *ctx;
} gxc_fence_ops;

/* the back-end's fences (GX2: timestamps; others: NULL members = never waits) */
const gxc_fence_ops *gxc_fence_default_ops(void);
gxc_fence gxc_fence_submit(void);
int gxc_fence_done(gxc_fence f);
void gxc_fence_wait(gxc_fence f);

#define GXC_STREAM_MAX_SEGMENTS 64

typedef struct gxc_stream_stats {
	uint64_t allocs, bytes, segments_entered, laps, waits, wait_us, too_big;
} gxc_stream_stats;

typedef struct gxc_stream {
	uint8_t *base;
	uint32_t size, seg_bytes, segments, pos, seg;
	int owns;
	uint64_t touched;		/* segments used at least once */
	gxc_fence guard[GXC_STREAM_MAX_SEGMENTS];
	gxc_fence_ops ops;
	gxc_stream_stats st;
} gxc_stream;

/* mem: NULL = allocate (GPU-visible, 256-aligned); else caller memory, 256-aligned, kept for the stream's life.
 * bytes is rounded down to a multiple of segments x 256; segments 3..GXC_STREAM_MAX_SEGMENTS. ops NULL = default. */
int gxc_stream_init(gxc_stream *s, void *mem, uint32_t bytes, uint32_t segments, const gxc_fence_ops *ops);
void gxc_stream_free(gxc_stream *s);
void *gxc_stream_alloc(gxc_stream *s, uint32_t bytes, uint32_t align);	/* align: a power of two <= 256 */
/* uniform block: bswap32 copy (swap.h) + GX2Invalidate(CPU | UNIFORM_BLOCK); size rounded up to 16 */
void *gxc_stream_put_swapped32(gxc_stream *s, const void *src, uint32_t bytes);
static inline const gxc_stream_stats *gxc_stream_stats_get(const gxc_stream *s) { return &s->st; }

#ifdef __cplusplus
}
#endif
#endif
