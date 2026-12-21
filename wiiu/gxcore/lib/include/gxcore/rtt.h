/* gxcore rtt: render-to-texture hazard tracking by memory range.
 *
 * The GPU keeps render-target writes in its colour cache; a later texture fetch of the same bytes reads stale memory
 * until GX2Invalidate(COLOR_BUFFER | TEXTURE) on the range (Cemu: its own target copy is synced by that invalidate).
 * The tracker records the ranges drawn to since their last invalidate; before a draw samples a range, it invalidates
 * only the drawn ranges that overlap it. For renderers whose targets and textures are guest memory in place (PSP
 * VRAM), where any texture may alias a target. Objects of the portable layer (gx.h) do the same with a per-texture
 * flag.
 *
 * Contract: the GPU owner thread only. The range list is bounded (GXC_RTT_MAX); when full, ranges merge into their
 * bounding range (more invalidation, never less). The invalidate callback gets (ptr, bytes): default = GX2Invalidate
 * on GX2, nothing on other back-ends. */
#ifndef GXCORE_RTT_H
#define GXCORE_RTT_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define GXC_RTT_MAX 32

typedef struct gxc_rtt {
	uint32_t n;
	struct { uintptr_t lo, hi; } r[GXC_RTT_MAX];	/* [lo, hi) */
	void (*invalidate)(void *ptr, size_t bytes);
	uint64_t invalidates, merges, marks;
} gxc_rtt;

void gxc_rtt_init(gxc_rtt *t, void (*invalidate)(void *ptr, size_t bytes));	/* NULL = the back-end's default */
void gxc_rtt_reset(gxc_rtt *t);			/* forget every range (e.g. after a full GPU drain + invalidate) */
/* a draw wrote [p, p + bytes) (call per draw; repeats of the last range cost a compare) */
void gxc_rtt_rendered(gxc_rtt *t, const void *p, size_t bytes);
/* a draw will sample [p, p + bytes): invalidates each overlapping drawn range and forgets it. 1 = something was
 * invalidated. */
int gxc_rtt_before_sample(gxc_rtt *t, const void *p, size_t bytes);

#ifdef __cplusplus
}
#endif
#endif
