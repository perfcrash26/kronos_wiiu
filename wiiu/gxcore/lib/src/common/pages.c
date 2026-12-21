/* gxcore pages (pages.h): the default dirty-page tracker. */
#include <stdlib.h>
#include <string.h>
#include "gxcore/pages.h"

static int if_dirty(void *c, uint32_t p) { return gxc_pagemap_is_dirty((const gxc_pagemap *)c, p); }
static int if_next(void *c, uint32_t f) { return gxc_pagemap_next_dirty((const gxc_pagemap *)c, f); }
static uint32_t if_take(void *c, uint32_t p) { return gxc_pagemap_take((gxc_pagemap *)c, p); }
static uint32_t if_gen(void *c, uint32_t p) { return ((const gxc_pagemap *)c)->gen[p]; }

int gxc_pagemap_init(gxc_pagemap *m, uint32_t base, uint32_t bytes, uint32_t page_shift)
{
	memset(m, 0, sizeof(*m));
	m->base = base;
	m->page_shift = page_shift;
	m->pages = (uint32_t)(((uint64_t)bytes + (1u << page_shift) - 1) >> page_shift);
	m->bits = (uint32_t *)calloc((m->pages + 31) / 32, 4);
	m->gen = (uint32_t *)calloc(m->pages ? m->pages : 1, 4);
	if (!m->bits || !m->gen) {
		gxc_pagemap_free(m);
		return 0;
	}
	m->iface.ctx = m;
	m->iface.page_shift = page_shift;
	m->iface.pages = m->pages;
	m->iface.is_dirty = if_dirty;
	m->iface.next_dirty = if_next;
	m->iface.take = if_take;
	m->iface.generation = if_gen;
	return 1;
}

void gxc_pagemap_free(gxc_pagemap *m)
{
	free(m->bits);
	free(m->gen);
	m->bits = m->gen = NULL;
	m->pages = 0;
}

static void mark_page(gxc_pagemap *m, uint32_t p)
{
	uint32_t b = 1u << (p & 31);
	if (!(m->bits[p >> 5] & b)) {
		m->bits[p >> 5] |= b;
		m->gen[p]++;
		m->dirty++;
		m->marks++;
	}
}

void gxc_pagemap_mark(gxc_pagemap *m, uint32_t addr, uint32_t bytes)
{
	uint64_t lo, hi, end = (uint64_t)m->base + ((uint64_t)m->pages << m->page_shift);
	uint32_t p;
	if (!bytes || addr >= end || (uint64_t)addr + bytes <= m->base)
		return;
	lo = addr < m->base ? m->base : addr;
	hi = (uint64_t)addr + bytes > end ? end : (uint64_t)addr + bytes;
	for (p = (uint32_t)((lo - m->base) >> m->page_shift); p <= (uint32_t)((hi - 1 - m->base) >> m->page_shift); p++)
		mark_page(m, p);
}

void gxc_pagemap_mark_all(gxc_pagemap *m)
{
	uint32_t p;
	for (p = 0; p < m->pages; p++)
		mark_page(m, p);
}

int gxc_pagemap_is_dirty(const gxc_pagemap *m, uint32_t page)
{
	return page < m->pages && (m->bits[page >> 5] >> (page & 31) & 1);
}

int gxc_pagemap_next_dirty(const gxc_pagemap *m, uint32_t from)
{
	uint32_t w;
	if (from >= m->pages)
		return -1;
	for (w = from >> 5; w < (m->pages + 31) / 32; w++) {
		uint32_t bits = m->bits[w];
		if (w == from >> 5)
			bits &= ~0u << (from & 31);
		if (bits) {
			uint32_t p = w * 32 + (uint32_t)__builtin_ctz(bits);
			return p < m->pages ? (int)p : -1;
		}
	}
	return -1;
}

uint32_t gxc_pagemap_take(gxc_pagemap *m, uint32_t page)
{
	uint32_t b;
	if (page >= m->pages)
		return 0;
	b = 1u << (page & 31);
	if (m->bits[page >> 5] & b) {
		m->bits[page >> 5] &= ~b;
		m->dirty--;
	}
	return m->gen[page];
}

void gxc_pagemap_clear_all(gxc_pagemap *m)
{
	memset(m->bits, 0, (m->pages + 31) / 32 * 4);
	m->dirty = 0;
}
