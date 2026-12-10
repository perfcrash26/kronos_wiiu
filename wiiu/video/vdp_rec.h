/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* vdp_rec: the recorded VDP stream between the emulation (core 1, vid_gx2.c) and the render thread (core 0,
 * gxr_replay.c).
 *
 * One single-producer / single-consumer ring of variable-size events (8-byte header + payload, 4-byte aligned). The
 * producer is the emulation thread only, the consumer is the render thread only. An event never wraps: when it does
 * not fit before the end of the buffer, a VREC_WRAP header (or nothing, if fewer than 8 bytes are left) sends the
 * consumer back to the start. When the ring is full the producer waits (counted: "full waits").
 *
 * Dirty tracking: the write handlers of VDP1 RAM (bus 0x5C0-0x5C7) and VDP2 RAM (0x5E0-0x5EF) in WriteByte/Word/Long
 * and CacheWriteByte/Word/LongList are wrapped by ours, which set a bit per 4 KB page and call Kronos's handler. The
 * lists are refilled by MappedMemoryInit (also after the video core's Init) and by nothing else for these ranges, so
 * vrec_wrap_check() re-wraps at every VDP1/VDP2 draw and then marks every page dirty (nothing written in between can
 * be missed). */
#ifndef VDP_REC_H
#define VDP_REC_H
#include <stdint.h>

/* the core's Wii U build defines __wiiu__ (Makefile, platform=wiiu), the frontends __WIIU__ */
#if defined(__WIIU__) || defined(__wiiu__)
#define VREC_WIIU 1
#endif

enum vrec_type {
	VREC_WRAP = 0,		/* back to the start of the buffer (no payload) */
	VREC_FRAME,		/* the frontend's frame number (bench tag), once per retro_run: u32 frame */
	VREC_VDP1_PAGES,	/* u32 count, then count x { u32 page, 4096 bytes } (VDP1 RAM, Saturn byte order) */
	VREC_VDP1_LIST_BEGIN,	/* struct vrec_vdp1_list */
	VREC_VDP1_LIST_END,	/* struct vrec_vdp1_list */
	VREC_VDP1_CMD,		/* struct vrec_vdp1_cmd; header arg = kind (enum vrec_vdp1_kind) */
	VREC_VDP1_CLIP,		/* struct vrec_vdp1_regs (after a user/system clip command); arg = kind */
	VREC_VDP1_LOCAL,	/* struct vrec_vdp1_regs (after a local-coordinate command) */
	VREC_VDP1_ERASE,	/* struct vrec_vdp1_erase */
	VREC_VDP1_SWAP,		/* u32 drawframe, u32 readframe (after the swap) */
	VREC_VDP1_FB_CPU,	/* u32 frame, u32 count, then count x { u32 row, 512 x u32 pixels } (CPU-written rows) */
	VREC_VDP2_PAGES,	/* u32 count, then count x { u32 page, 4096 bytes } (VDP2 RAM, Saturn byte order) */
	VREC_VDP2_FRAME,	/* struct vrec_vdp2_frame, then lines x Vdp2, lines x s32 colour-RAM index,
				   and (flag VREC_F2_CELLSCROLL) lines x struct CellScrollData */
	VREC_CRAM_VERSION,	/* u32 index, 4096 bytes of colour RAM (raw) */
	VREC_COMPOSE,		/* struct vrec_compose */
	VREC_READBACK,		/* u32 frame: the CPU read the VDP1 framebuffer (a marker for now) */
	VREC_INVALIDATE_ALL,	/* VDP RAM was replaced (state load, first wrap): the pages follow */
	VREC_QUIT,		/* the producer stops: the consumer drains and idles */
	VREC_COUNT
};

enum vrec_vdp1_kind { VREC_K_NORMAL = 0, VREC_K_SCALED, VREC_K_DISTORTED, VREC_K_POLYGON, VREC_K_POLYLINE, VREC_K_LINE,
		      VREC_K_USERCLIP, VREC_K_SYSCLIP, VREC_K_LOCAL };

struct vrec_hdr {
	uint16_t type;
	uint16_t arg;
	uint32_t size;		/* payload bytes (a multiple of 4), header not included */
};

struct vrec_vdp1_regs {		/* VDP1 clip/local state when the event was recorded */
	int32_t sysclip_x1, sysclip_y1, sysclip_x2, sysclip_y2;
	int32_t userclip_x1, userclip_y1, userclip_x2, userclip_y2;
	int32_t local_x, local_y;
};

#ifdef VDP1_H
/* VREC_VDP1_CMD payload (vid_gx2.c records it, gxr_vdp1.c draws it): the command as vdp1.c decoded it (corners after
   local coordinates, w/h, flip, Gouraud), the clip/local registers, the frame it draws into */
struct vrec_vdp1_cmd_ev {
	vdp1cmd_struct cmd;
	struct vrec_vdp1_regs regs;
	uint32_t drawframe;
};
#endif

struct vrec_vdp1_list {
	uint32_t drawframe, readframe, tvmr, fbcr, ptmr;
};

struct vrec_vdp1_erase {
	uint32_t frame, ewdr, ewlr, ewrr, tvmr, cycles;
};

#define VREC_F2_DISPLAY_ON 1	/* TVMD bit 15 at VBlank-in */
#define VREC_F2_CELLSCROLL 2	/* cell scroll rows follow (some line enables NBG0/1 vertical cell scroll) */

struct vrec_vdp2_frame {
	uint32_t lines;		/* yabsys.VBlankLineCount at VBlank-in, at most 270 */
	uint32_t flags;
	uint32_t vdp2_size;	/* sizeof(Vdp2) of the recording build */
	uint32_t is_pal;
};

struct vrec_compose {
	uint32_t frame;		/* frontend frame tag (VREC_FRAME) of the frame this picture belongs to */
	uint32_t readframe;	/* the VDP1 framebuffer to show */
	uint32_t display_on;
	uint32_t vdp2_seq;	/* number of VDP2_FRAME events so far: the one this compose uses */
};

/* ---- producer side (emulation thread) ---- */
int vrec_init(uint32_t bytes);		/* power of two; 0 on failure. Idempotent. */
void *vrec_begin(enum vrec_type type, uint16_t arg, uint32_t size);	/* payload space; waits while the ring is full */
void vrec_commit(void);			/* publishes the event begun last */
void vrec_put(enum vrec_type type, uint16_t arg, const void *data, uint32_t size);	/* begin + copy + commit */
void vrec_wrap_check(void);		/* (re)installs the dirty-page wrappers */
void vrec_vdp1_flush_pages(void);	/* VDP1_PAGES for dirty VDP1 RAM, before a VDP1 draw event */
void vrec_vdp2_flush_pages(void);	/* VDP2_PAGES for dirty VDP2 RAM */
void vrec_invalidate_all(void);		/* every page dirty + VREC_INVALIDATE_ALL */
int vrec_vdp2_dirty(unsigned page);	/* written since the last VDP2_PAGES (checks of the render side's copy) */
uint32_t vrec_used(void);		/* bytes in the ring now */
/* called by a producer that has waited for space for about 2 s (and every 2 s after): the render thread's state */
extern void (*vrec_stall_hook)(double waited_s);

/* recording cost: the recorder's entry points are bracketed with these (nesting allowed) */
void vrec_cost_enter(void);
void vrec_cost_leave(void);

/* ---- consumer side (render thread) ---- */
/* the next event, or NULL when the ring is empty; valid until vrec_release */
const struct vrec_hdr *vrec_peek(void);
void vrec_release(const struct vrec_hdr *h);

/* ---- statistics (producer side; read by the frontend's log) ---- */
struct vrec_stats {
	uint64_t events[VREC_COUNT];	/* since start */
	uint64_t bytes;			/* since start, headers included */
	uint32_t high_water;		/* most bytes in the ring at a commit */
	uint32_t full_waits;		/* commits that had to wait for space */
	uint64_t wait_ticks;		/* time spent waiting for space */
	uint64_t cost_ticks;		/* time inside the recorder (vrec_cost_enter/leave), waits included */
	/* per frame (between two VREC_FRAME marks) */
	uint32_t frames;
	uint64_t max_events_frame, max_bytes_frame, max_cost_ticks_frame;
	uint64_t mark_events, mark_bytes, mark_cost_ticks;	/* totals at the last mark */
	uint32_t ring_size;
	uint64_t vdp1_pages, vdp2_pages, cram_versions, fb_rows, vdp1_cmds;
};
extern struct vrec_stats vrec_stats;
uint64_t vrec_ticks(void);		/* Wii U: OSGetSystemTime ticks; x86: ns */
double vrec_ticks_us(uint64_t t);
void vrec_frame_mark(uint32_t frame);	/* closes the frame's statistics, then VREC_FRAME */
extern uint32_t vrec_frame_tag;		/* the last frame mark */
/* one log line: totals, per-frame means and maxima since start */
void vrec_stats_line(char *buf, unsigned size);

#endif
