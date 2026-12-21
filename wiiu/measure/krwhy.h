/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* F5 measurement: why the block cache compiles a block (bench why=1). Each compile after the window's start gets one
 * class: the block's start entry was never in a compiled block (first), or the last thing that removed the compiled
 * block that held it: a write (by which CPU, on-chip / mapped DMA, SCU DMA and other notifies), an interpreter hook
 * (interrupt entry, interrupt return placed / cleared), a mirror, an eviction, a flush (pool, code area, other) ...
 * A start where no compiled block started before, but inside what a removed block held, is "split" with that cause; a start
 * where one did is classed by what removed that one, even when an overlapping block compiled since covers it.
 *
 * CONTRACT
 *   State     one byte per table entry (cpu x area): 0 never in a compiled block, KRW_LIVE in a live compiled block, else
 *             the cause that removed it. A flush turns every KRW_LIVE entry into the flush's cause.
 *   Counts    from frame `from` on: compiles per class, discards per cause; per block (cpu, pc) its compiles, the class
 *             of the last one and the last write that removed it (address, writer, writer's PC).
 *   Off       krwhy_on 0 (KR_MEASURE=0: the constant 0, no code). The pure part (krwhy_*) has no core headers, so the
 *             unit suite (case F5a) drives it with hand-made events. Emulation thread; a discard from the SCU DMA
 *             thread is counted without a lock (measurement only). */
#ifndef KRWHY_H
#define KRWHY_H
#include <stdint.h>

enum {
	KRW_NONE,	/* 0: never in a compiled block */
	KRW_LIVE,
	/* writes (SH2WriteNotify reached the block cache and changed an entry of it) */
	KRW_W_CPU0, KRW_W_CPU1,	/* a store of that SH-2 (SH2MappedMemoryWrite*) */
	KRW_W_DMA,		/* DMAMappedMemoryWrite* (on-chip DMA, C) */
	KRW_W_NOTIFY,		/* any other notify (SCU DMA, state load, cheats) */
	/* interpreter hooks (KRBLK_TOUCH in sh2int.c) */
	KRW_H_INT,		/* interrupt entry (decodeInt at the next PC; also the BUP hooks) */
	KRW_H_RETSET,		/* interrupt return placed (outOfInt) */
	KRW_H_RETCLR,		/* interrupt return taken away (decode again) */
	/* the block cache itself */
	KRW_MIRROR, KRW_EVICT, KRW_DISC_OTHER,
	/* flushes */
	KRW_F_POOL, KRW_F_CC, KRW_F_OTHER, KRW_F_EXT,	/* pool full, code area full, other thread, outside (load, init) */
	KRW_N
};
#define KRWC_FIRST 0		/* a compile class is a cause, or KRWC_SPLIT | cause, or KRWC_FIRST */
#define KRWC_SPLIT 0x40

typedef struct {
	uint32_t addr, len, wpc;
	int src;	/* KRW_W_* */
} krwhy_write;

int krwhy_init(const uint32_t entries[3], int from);	/* entries per area (BIOS, Low, High); counts from frame `from` */
void krwhy_free(void);
void krwhy_frame(void);
/* a compiled block [idx, end) of that CPU and area was removed; w: the write that did it, or NULL */
void krwhy_discarded(int cpu, int area, uint32_t idx, uint32_t end, uint32_t pc, int cause, const krwhy_write *w);
void krwhy_flushed(int cause);
/* a block [idx, end) was compiled (hash: of its words, length and PC; 0 if not known): its class */
int krwhy_compiled(int cpu, int area, uint32_t idx, uint32_t end, uint32_t pc, uint32_t hash);
/* of the window's compiles of class c: how many had the same words (hash) as the last compile of that block (cpu, pc) since
   the last flush (its code still in the code area), or as one of its last KRWHY_KEEP compiles */
#define KRWHY_KEEP 4
uint32_t krwhy_same_last(int c);
uint32_t krwhy_same_any(int c);
/* F5 revive (krblk.c blk_revive): a discarded block [idx, end) taken back without a compile: its entries live again. Counted
   in the window; and the frame of the first code-area flush (0: none yet), counted from krwhy_init */
void krwhy_revived(int cpu, int area, uint32_t idx, uint32_t end, uint32_t pc);
uint32_t krwhy_revives(void);
uint32_t krwhy_first_cc_frame(void);
/* totals of the window: compiles of class c (c < KRWC_SPLIT + KRW_N), discards of cause c; frames counted */
uint32_t krwhy_compiles(int c);
uint32_t krwhy_discards(int c);
uint32_t krwhy_frames(void);
const char *krwhy_name(int c);
void krwhy_report(const char *label, void (*line)(const char *));

/* the state behind the hooks (KRWHY_SRC in wiiu/include/krhooks.h) */
#if defined(KR_MEASURE) && KR_MEASURE
extern int krwhy_on;
extern int krwhy_src;		/* the writer of the notify under way (KRW_W_*), set by memory.c */
extern uint32_t krwhy_wpc;	/* a CPU store: that CPU's PC */
#else
#define krwhy_on 0
#endif

#endif
