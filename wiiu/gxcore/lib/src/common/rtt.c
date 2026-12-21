/* gxcore rtt (rtt.h): render-to-texture hazards by memory range. */
#include <string.h>
#include "gxcore/rtt.h"
#ifdef GXC_BACKEND_GX2
#include <gx2/mem.h>
static void default_invalidate(void *p, size_t bytes)
{
	GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE), p, (uint32_t)bytes);
}
#else
static void default_invalidate(void *p, size_t bytes)
{
	(void)p;
	(void)bytes;
}
#endif

void gxc_rtt_init(gxc_rtt *t, void (*invalidate)(void *, size_t))
{
	memset(t, 0, sizeof(*t));
	t->invalidate = invalidate ? invalidate : default_invalidate;
}

void gxc_rtt_reset(gxc_rtt *t)
{
	t->n = 0;
}

void gxc_rtt_rendered(gxc_rtt *t, const void *p, size_t bytes)
{
	uintptr_t lo = (uintptr_t)p, hi = lo + bytes;
	uint32_t i;
	if (!bytes)
		return;
	t->marks++;
	/* the common case: the same target as the last draw */
	if (t->n && t->r[t->n - 1].lo <= lo && hi <= t->r[t->n - 1].hi)
		return;
	for (i = 0; i < t->n; i++)
		if (lo <= t->r[i].hi && t->r[i].lo <= hi) {	/* overlapping or touching: grow it */
			if (lo < t->r[i].lo)
				t->r[i].lo = lo;
			if (hi > t->r[i].hi)
				t->r[i].hi = hi;
			return;
		}
	if (t->n == GXC_RTT_MAX) {	/* full: one bounding range (more invalidation, never less) */
		for (i = 0; i < t->n; i++) {
			if (t->r[i].lo < lo)
				lo = t->r[i].lo;
			if (t->r[i].hi > hi)
				hi = t->r[i].hi;
		}
		t->n = 0;
		t->merges++;
	}
	t->r[t->n].lo = lo;
	t->r[t->n].hi = hi;
	t->n++;
}

int gxc_rtt_before_sample(gxc_rtt *t, const void *p, size_t bytes)
{
	uintptr_t lo = (uintptr_t)p, hi = lo + bytes;
	uint32_t i = 0;
	int hit = 0;
	while (i < t->n) {
		if (lo < t->r[i].hi && t->r[i].lo < hi) {
			t->invalidate((void *)t->r[i].lo, t->r[i].hi - t->r[i].lo);
			t->invalidates++;
			t->r[i] = t->r[--t->n];
			hit = 1;
			continue;
		}
		i++;
	}
	return hit;
}
