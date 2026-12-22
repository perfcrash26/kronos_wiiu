/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* vdp_rec: the recorded VDP stream (see vdp_rec.h and wiiu/DESIGN-WiiU.md). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "memory.h"
#include "sh2core.h"
#include "vdp1.h"
#include "vdp2.h"
#include "vdp_rec.h"
#include "krcensus.h"
#include "krplay.h"

#ifdef VREC_WIIU
#include <coreinit/thread.h>
#include <coreinit/time.h>
#else
#include <sched.h>
#include <time.h>
#endif

struct vrec_stats vrec_stats;
uint32_t vrec_frame_tag;
void (*vrec_stall_hook)(double waited_s);

/* ---- time ---- */
uint64_t vrec_ticks(void)
{
#ifdef VREC_WIIU
	return (uint64_t)OSGetSystemTime();
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000u + ts.tv_nsec;
#endif
}

double vrec_ticks_us(uint64_t t)
{
#ifdef VREC_WIIU
	return (double)t * 1e6 / (double)OSSecondsToTicks(1);
#else
	return (double)t / 1000.0;
#endif
}

static void wait_a_little(void)
{
#ifdef VREC_WIIU
	OSSleepTicks(OSMicrosecondsToTicks(50));
#else
	sched_yield();
#endif
}

/* ---- the ring ---- */
static uint8_t *ring;
static uint32_t ring_size, ring_mask;
static uint32_t head;		/* producer's position (monotonic, wraps at 2^32 like the others) */
static uint32_t pub_head;	/* published head (release) */
static uint32_t tail;		/* consumer's position, published (release) */
static uint32_t cur_off, cur_total, cur_type;

int vrec_init(uint32_t bytes)
{
	if (ring)
		return 1;
	ring = (uint8_t *)malloc(bytes);
	if (!ring)
		return 0;
	ring_size = bytes;
	ring_mask = bytes - 1;
	head = pub_head = tail = 0;
	vrec_stats.ring_size = bytes;
	return 1;
}

uint32_t vrec_used(void)
{
	return head - __atomic_load_n(&tail, __ATOMIC_ACQUIRE);
}

/* waits until `need` bytes are free after head */
static void wait_space(uint32_t need)
{
	uint64_t t0;
	if (ring_size - (head - __atomic_load_n(&tail, __ATOMIC_ACQUIRE)) >= need)
		return;
	t0 = vrec_ticks();
	vrec_stats.full_waits++;
	/* what is written so far must be visible, or the consumer could wait for us */
	__atomic_store_n(&pub_head, head, __ATOMIC_RELEASE);
	{
		uint64_t next = t0 + (vrec_ticks_us(1) > 0 ? (uint64_t)(2e6 / vrec_ticks_us(1)) : 0);
		while (ring_size - (head - __atomic_load_n(&tail, __ATOMIC_ACQUIRE)) < need) {
			wait_a_little();
			if (vrec_stall_hook && vrec_ticks() > next) {
				vrec_stall_hook(vrec_ticks_us(vrec_ticks() - t0) / 1e6);
				next = vrec_ticks() + (uint64_t)(2e6 / vrec_ticks_us(1));
			}
		}
	}
	vrec_stats.wait_ticks += vrec_ticks() - t0;
}

void *vrec_begin(enum vrec_type type, uint16_t arg, uint32_t size)
{
	uint32_t total = 8 + ((size + 3) & ~3u), off;
	struct vrec_hdr *h;
	if (!ring || total > ring_size / 2)
		return NULL;
	off = head & ring_mask;
	if (off + total > ring_size) {	/* never split an event: skip the rest of the buffer */
		uint32_t pad = ring_size - off;
		wait_space(pad);
		if (pad >= 8) {
			h = (struct vrec_hdr *)(ring + off);
			h->type = VREC_WRAP;
			h->arg = 0;
			h->size = pad - 8;
		}
		head += pad;
		vrec_stats.bytes += pad;
		off = 0;
	}
	wait_space(total);
	h = (struct vrec_hdr *)(ring + off);
	h->type = (uint16_t)type;
	h->arg = arg;
	h->size = (size + 3) & ~3u;
	cur_off = off;
	cur_total = total;
	cur_type = type;
	return h + 1;
}

void vrec_commit(void)
{
	uint32_t used;
	head += cur_total;
	__atomic_store_n(&pub_head, head, __ATOMIC_RELEASE);
	vrec_stats.events[cur_type]++;
	vrec_stats.bytes += cur_total;
	used = head - __atomic_load_n(&tail, __ATOMIC_ACQUIRE);
	if (used > vrec_stats.high_water)
		vrec_stats.high_water = used;
}

void vrec_put(enum vrec_type type, uint16_t arg, const void *data, uint32_t size)
{
	void *p = vrec_begin(type, arg, size);
	if (!p)
		return;
	if (size)
		memcpy(p, data, size);
	vrec_commit();
}

const struct vrec_hdr *vrec_peek(void)
{
	for (;;) {
		uint32_t t = tail, h = __atomic_load_n(&pub_head, __ATOMIC_ACQUIRE), off;
		const struct vrec_hdr *e;
		if (t == h)
			return NULL;
		off = t & ring_mask;
		if (ring_size - off < 8) {
			__atomic_store_n(&tail, t + (ring_size - off), __ATOMIC_RELEASE);
			continue;
		}
		e = (const struct vrec_hdr *)(ring + off);
		if (e->type == VREC_WRAP) {
			__atomic_store_n(&tail, t + (ring_size - off), __ATOMIC_RELEASE);
			continue;
		}
		return e;
	}
}

void vrec_release(const struct vrec_hdr *e)
{
	__atomic_store_n(&tail, tail + 8 + e->size, __ATOMIC_RELEASE);
}

/* ---- recording cost ---- */
static int cost_depth;
static uint64_t cost_t0;

void vrec_cost_enter(void)
{
	if (cost_depth++ == 0)
		cost_t0 = vrec_ticks();
}

void vrec_cost_leave(void)
{
	if (--cost_depth == 0)
		vrec_stats.cost_ticks += vrec_ticks() - cost_t0;
}

static uint64_t events_total(void)
{
	uint64_t n = 0;
	int i;
	for (i = 1; i < VREC_COUNT; i++)
		n += vrec_stats.events[i];
	return n;
}

void vrec_frame_mark(uint32_t frame)
{
	struct vrec_stats *s = &vrec_stats;
	uint64_t ev = events_total(), by = s->bytes, co = s->cost_ticks;
	if (!ring)
		return;
	if (s->frames) {
		if (ev - s->mark_events > s->max_events_frame)
			s->max_events_frame = ev - s->mark_events;
		if (by - s->mark_bytes > s->max_bytes_frame)
			s->max_bytes_frame = by - s->mark_bytes;
		if (co - s->mark_cost_ticks > s->max_cost_ticks_frame)
			s->max_cost_ticks_frame = co - s->mark_cost_ticks;
	}
	s->frames++;
	vrec_frame_tag = frame;
	vrec_cost_enter();
	vrec_put(VREC_FRAME, 0, &frame, 4);
	vrec_cost_leave();
	/* the mark's own event and cost go to the next frame */
	s->mark_events = ev;
	s->mark_bytes = by;
	s->mark_cost_ticks = co;
	if (krc_on) {
		struct krc_ring r;
		r.bytes = by;
		r.events = ev;
		r.v1_pages = s->vdp1_pages;
		r.v2_pages = s->vdp2_pages;
		r.cram_versions = s->cram_versions;
		r.fb_rows = s->fb_rows;
		r.readbacks = s->events[VREC_READBACK];
		r.full_waits = s->full_waits;
		r.cost_us = vrec_ticks_us(co);
		krc_frame(frame, &r);
	}
}

void vrec_stats_line(char *buf, unsigned size)
{
	struct vrec_stats *s = &vrec_stats;
	double n = s->frames > 1 ? (double)(s->frames - 1) : 1.0;
	uint64_t ev = events_total();
	snprintf(buf, size,
		 "frames=%u events=%llu ev_per_frame=%.1f ev_max=%llu kb_per_frame=%.1f kb_max=%.1f "
		 "cost_us_per_frame=%.1f cost_us_max=%.1f ring_kb=%u high_water_kb=%.1f full_waits=%u wait_ms=%.1f "
		 "cmds=%llu vdp1_pages=%llu vdp2_pages=%llu cram_versions=%llu fb_rows=%llu compose=%llu readback=%llu",
		 s->frames, (unsigned long long)ev, ev / n, (unsigned long long)s->max_events_frame,
		 s->bytes / 1024.0 / n, s->max_bytes_frame / 1024.0, vrec_ticks_us(s->cost_ticks) / n,
		 vrec_ticks_us(s->max_cost_ticks_frame), s->ring_size / 1024, s->high_water / 1024.0, s->full_waits,
		 vrec_ticks_us(s->wait_ticks) / 1000.0, (unsigned long long)s->vdp1_cmds,
		 (unsigned long long)s->vdp1_pages, (unsigned long long)s->vdp2_pages,
		 (unsigned long long)s->cram_versions, (unsigned long long)s->fb_rows,
		 (unsigned long long)s->events[VREC_COMPOSE], (unsigned long long)s->events[VREC_READBACK]);
}

/* ---- dirty pages: wrappers of the VDP1/VDP2 RAM write handlers ---- */
#define VDP1_PAGES 128		/* 512 KB */
#define VDP2_PAGES 256		/* up to 1 MB (VRSIZE: Kronos masks with 0xEFFFF) */
static uint32_t dirty1[VDP1_PAGES / 32], dirty2[VDP2_PAGES / 32];
static int any1, any2;

#define V1_FIRST 0x5C0
#define V1_LAST 0x5C7
#define V2_FIRST 0x5E0
#define V2_LAST 0x5EF

/* Kronos's handlers, per bus entry (index = (addr >> 16) & 0xFFF), for the plain and the cache lists */
static writebytefunc o_wb[2][0x1000];
static writewordfunc o_ww[2][0x1000];
static writelongfunc o_wl[2][0x1000];

static inline void mark1(u32 addr)
{
	u32 p = (addr & 0x7FFFF) >> 12;
	dirty1[p >> 5] |= 1u << (p & 31);
	any1 = 1;
}

static inline void mark2(u32 addr)
{
	u32 a = (Vdp2Regs->VRSIZE & 0x8000) ? (addr & 0xEFFFF) : (addr & 0x7FFFF), p = a >> 12;
	dirty2[p >> 5] |= 1u << (p & 31);
	any2 = 1;
}

#define WRAPPERS(L, IDX, MARK)                                                                                     \
	static void FASTCALL w##MARK##b##L(SH2_struct *c, u8 *m, u32 a, u8 v)                                      \
	{                                                                                                          \
		MARK(a);                                                                                           \
		o_wb[IDX][(a >> 16) & 0xFFF](c, m, a, v);                                                          \
	}                                                                                                          \
	static void FASTCALL w##MARK##w##L(SH2_struct *c, u8 *m, u32 a, u16 v)                                     \
	{                                                                                                          \
		MARK(a);                                                                                           \
		o_ww[IDX][(a >> 16) & 0xFFF](c, m, a, v);                                                          \
	}                                                                                                          \
	static void FASTCALL w##MARK##l##L(SH2_struct *c, u8 *m, u32 a, u32 v)                                     \
	{                                                                                                          \
		MARK(a);                                                                                           \
		o_wl[IDX][(a >> 16) & 0xFFF](c, m, a, v);                                                          \
	}
WRAPPERS(p, 0, mark1)
WRAPPERS(c, 1, mark1)
WRAPPERS(p, 0, mark2)
WRAPPERS(c, 1, mark2)

/* returns 1 when an entry had to be (re)wrapped */
static int wrap_range(int first, int last, writebytefunc wbp, writewordfunc wwp, writelongfunc wlp, writebytefunc wbc,
		      writewordfunc wwc, writelongfunc wlc)
{
	int i, changed = 0;
	for (i = first; i <= last; i++) {
		if (WriteByteList[i] != wbp) {
			o_wb[0][i] = WriteByteList[i];
			WriteByteList[i] = wbp;
			changed = 1;
		}
		if (WriteWordList[i] != wwp) {
			o_ww[0][i] = WriteWordList[i];
			WriteWordList[i] = wwp;
			changed = 1;
		}
		if (WriteLongList[i] != wlp) {
			o_wl[0][i] = WriteLongList[i];
			WriteLongList[i] = wlp;
			changed = 1;
		}
		if (CacheWriteByteList[i] != wbc) {
			o_wb[1][i] = CacheWriteByteList[i];
			CacheWriteByteList[i] = wbc;
			changed = 1;
		}
		if (CacheWriteWordList[i] != wwc) {
			o_ww[1][i] = CacheWriteWordList[i];
			CacheWriteWordList[i] = wwc;
			changed = 1;
		}
		if (CacheWriteLongList[i] != wlc) {
			o_wl[1][i] = CacheWriteLongList[i];
			CacheWriteLongList[i] = wlc;
			changed = 1;
		}
	}
	return changed;
}

void vrec_wrap_check(void)
{
	int changed;
	if (!ring || krplay_on)	/* recording: krplay.c's handlers are in front of these */
		return;
	changed = wrap_range(V1_FIRST, V1_LAST, wmark1bp, wmark1wp, wmark1lp, wmark1bc, wmark1wc, wmark1lc);
	changed |= wrap_range(V2_FIRST, V2_LAST, wmark2bp, wmark2wp, wmark2lp, wmark2bc, wmark2wc, wmark2lc);
	if (changed)	/* the lists were refilled: writes since then went past us */
		vrec_invalidate_all();
}

void vrec_invalidate_all(void)
{
	if (!ring)
		return;
	memset(dirty1, 0xFF, sizeof(dirty1));
	memset(dirty2, 0xFF, sizeof(dirty2));
	any1 = any2 = 1;
	vrec_put(VREC_INVALIDATE_ALL, 0, NULL, 0);
}

/* dirty pages of one RAM into events of at most 32 pages (~128 KB) */
static void flush_pages(enum vrec_type type, uint32_t *dirty, int npages, const u8 *ram, uint64_t *counter)
{
	int p = 0;
	while (p < npages) {
		int n = 0, q;
		uint32_t *out;
		for (q = p; q < npages && n < 32; q++)
			if (dirty[q >> 5] & (1u << (q & 31)))
				n++;
		if (!n)
			break;
		out = (uint32_t *)vrec_begin(type, 0, 4 + n * (4 + 4096));
		if (!out)
			return;
		*out++ = n;
		for (n = 0; p < npages && n < 32; p++)
			if (dirty[p >> 5] & (1u << (p & 31))) {
				dirty[p >> 5] &= ~(1u << (p & 31));
				*out++ = p;
				memcpy(out, ram + p * 4096, 4096);
				out += 1024;
				n++;
			}
		vrec_commit();
		*counter += n;
	}
}

void vrec_vdp1_flush_pages(void)
{
	if (!any1 || !ring)
		return;
	flush_pages(VREC_VDP1_PAGES, dirty1, VDP1_PAGES, Vdp1Ram, &vrec_stats.vdp1_pages);
	any1 = 0;
}

int vrec_vdp2_dirty(unsigned page)
{
	return page < VDP2_PAGES && (dirty2[page >> 5] & (1u << (page & 31))) != 0;
}

void vrec_dirty_bits(uint32_t v1[4], uint32_t v2[8])
{
	memcpy(v1, dirty1, sizeof(dirty1));
	memcpy(v2, dirty2, sizeof(dirty2));
}

void vrec_vdp2_flush_pages(void)
{
	if (!any2 || !ring)
		return;
	/* pages above 512 KB only exist with the 4 Mbit VRAM extension (VRSIZE): keep their bits until then */
	flush_pages(VREC_VDP2_PAGES, dirty2, (Vdp2Regs->VRSIZE & 0x8000) ? VDP2_PAGES : 128, Vdp2Ram,
		    &vrec_stats.vdp2_pages);
	any2 = 0;
}
