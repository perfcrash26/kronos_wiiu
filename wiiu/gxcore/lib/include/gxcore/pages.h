/* gxcore pages: the dirty-page tracker interface (I13) and a default bitmap implementation.
 *
 * A guest marks the pages its CPU wrote (memory write handlers, JIT store hooks, DMA); the renderer side asks which
 * pages changed since it last took them, and caches derived data by (page, generation).
 *
 * Contract: one thread owns a tracker (marks, takes and clears happen on it, normally the emulation thread); dirty
 * pages reach the GPU thread as events (spsc.h), never by sharing the tracker. Addresses are guest addresses,
 * relative to the tracker's base. Out-of-range marks are clipped. */
#ifndef GXCORE_PAGES_H
#define GXCORE_PAGES_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* the interface: a guest with its own tracking (e.g. JIT store tracking) fills this so shared code (census,
 * snapshots) can read it */
typedef struct gxc_page_tracker {
	void *ctx;
	uint32_t page_shift;			/* log2 page size (12 = 4 KB) */
	uint32_t pages;
	int (*is_dirty)(void *ctx, uint32_t page);
	int (*next_dirty)(void *ctx, uint32_t from);	/* first dirty page >= from, or -1 */
	uint32_t (*take)(void *ctx, uint32_t page);	/* clear the page, return its generation */
	uint32_t (*generation)(void *ctx, uint32_t page);
} gxc_page_tracker;

/* the default implementation: a bitmap + a generation per page (bumped when a clean page becomes dirty) */
typedef struct gxc_pagemap {
	uint32_t base, page_shift, pages;
	uint32_t *bits;		/* pages / 32 words */
	uint32_t *gen;		/* pages */
	uint32_t dirty;		/* dirty pages now */
	uint64_t marks;		/* clean -> dirty transitions since init */
	gxc_page_tracker iface;
} gxc_pagemap;

/* covers [base, base + bytes); allocates its arrays (0 = out of memory) */
int gxc_pagemap_init(gxc_pagemap *m, uint32_t base, uint32_t bytes, uint32_t page_shift);
void gxc_pagemap_free(gxc_pagemap *m);
void gxc_pagemap_mark(gxc_pagemap *m, uint32_t addr, uint32_t bytes);
void gxc_pagemap_mark_all(gxc_pagemap *m);			/* memory replaced (state load) */
int gxc_pagemap_is_dirty(const gxc_pagemap *m, uint32_t page);
int gxc_pagemap_next_dirty(const gxc_pagemap *m, uint32_t from);	/* -1 = none */
uint32_t gxc_pagemap_take(gxc_pagemap *m, uint32_t page);	/* clears; returns the generation */
void gxc_pagemap_clear_all(gxc_pagemap *m);
static inline uint32_t gxc_pagemap_generation(const gxc_pagemap *m, uint32_t page) { return m->gen[page]; }
static inline const gxc_page_tracker *gxc_pagemap_tracker(const gxc_pagemap *m) { return &m->iface; }

#ifdef __cplusplus
}
#endif
#endif
