/*  Wii U port of Kronos: the parts of the SH-2 block cache core shared by its own files (krblk.h is its interface):
      krblk.c         the core: lookup, the dispatcher (krblk_exec), the SH2Interface, init
      krblk_pool.c    the block pool and the per-CPU tables: building, discarding and flushing blocks, page counts and
                      code-page tags, the interpreter's table hooks (krblk_touch, krblk_decoded)
      krblk_revive.c  F5: a discarded compiled block taken back
      krblk_notify.c  SH2WriteNotify and its filter
    The short names below are macros for prefixed globals (as krppc_int.h does): include this header last.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/
#ifndef KRBLK_INT_H
#define KRBLK_INT_H

#include "memory.h"
#include "krblk.h"
#include "krwhy.h"

#define POOL_BLOCKS krblk_pool_blocks

/* krblk_pool.c: the pool (index 0 is never used: "no block" in the tables), its top, per CPU and area the pool index
   of the block that starts at each entry, the area of each interpreter table id (KRBLK_AREA_*, or KRBLK_AREA_NONE) */
extern const u32 krblk_i_area_entries[3];   /* = cacheSize of ids 0, 1, 6 */
extern krblk *krblk_i_pool;
extern u32 krblk_i_pool_used;
extern u32 *krblk_i_table[2][3];
extern u8 krblk_i_area_of_id[9];
extern u32 krblk_flush_gen;   /* counts flushes: pool indices from before are void */
#define area_entries krblk_i_area_entries
#define pool         krblk_i_pool
#define pool_used    krblk_i_pool_used
#define table        krblk_i_table
#define area_of_id   krblk_i_area_of_id
/* a discarded block's functions ran (krblk_exec goes on from the table without the loop test and clears it) */
extern int krblk_stopped;
/* b's entries in the page counts (add 1 / -1); discard b; build the block at pc (NULL: through the table); the block
   at pc if it is built; free the pool */
void krblk_i_pages(const krblk *b, int add);
void krblk_i_discard(krblk *b);
krblk *krblk_i_build(SH2_struct *sh, int area, u32 idx, u32 pc);
krblk *krblk_i_peek(SH2_struct *sh, u32 pc);
void krblk_i_free(void);
#define blk_pages   krblk_i_pages
#define blk_discard krblk_i_discard
#define blk_build   krblk_i_build
#define blk_peek    krblk_i_peek
#define blk_free    krblk_i_free

#if KR_MEASURE
/* F5 measurement (krwhy.h, krblk_pool.c): the cause of the discards under way, the cause of the next flush, a notify
   under way and its write */
extern int krblk_i_why_cause, krblk_i_why_flush, krblk_i_why_in_notify;
extern krwhy_write krblk_i_why_w;
#define why_cause     krblk_i_why_cause
#define why_flush     krblk_i_why_flush
#define why_in_notify krblk_i_why_in_notify
#define why_w         krblk_i_why_w
#define WHY_CAUSE(c) (why_cause = (c))
#define WHY_FLUSH(c) (why_flush = (c))
#else
#define WHY_CAUSE(c) ((void)0)
#define WHY_FLUSH(c) ((void)0)
#endif

/* krblk_revive.c (F5, krblk_revive): a compiled block is discarded (remember it); the code area is emptied (forget
   them all); the block discarded at pc taken back when a build there would make the very same block, else NULL */
void krblk_i_revive_note(const krblk *b);
void krblk_i_revive_forget(void);
krblk *krblk_i_revive(int cpu, int area, u32 idx, u32 pc, const opcode_func *code, u32 mask);
#define blk_revive krblk_i_revive

/* krblk_notify.c: the core's WriteNotify */
void krblk_i_write_notify(SH2_struct *context, u32 start, u32 length);
#define krblk_write_notify krblk_i_write_notify

static INLINE u16 raw_word(int area, u32 idx)
{
   switch (area)
   {
   case KRBLK_AREA_BIOS: return T2ReadWord(BiosRom, (idx << 1) & 0x7FFFF);
   case KRBLK_AREA_LWRAM: return T2ReadWord(LowWram, (idx << 1) & 0xFFFFF);
   default: return T2ReadWord(HighWram, (idx << 1) & 0xFFFFF);
   }
}

#endif
