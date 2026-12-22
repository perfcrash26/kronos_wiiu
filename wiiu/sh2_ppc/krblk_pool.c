/*  Wii U port of Kronos: the SH-2 block cache's pool (krblk_int.h). Owns the blocks, the per-CPU tables of block
    starts and page counts, the code-page tags (krblk_codepg) and the F5 measurement's causes. Entry points: build,
    lookup without building (peek), discard, flush (krblk_flush_all), the interpreter's table hooks (krblk_touch,
    krblk_decoded), and for the recompiler and the tests the pool itself (krblk_pool_base, krblk_pool_used, krblk_at).

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh2core.h"
#include "memory.h"
#include "yabause.h"
#include "krblk.h"
#include "krppc.h"
#include "krledger.h"
#include "krprobe.h"
#include "krhot.h"
#include "krwhy.h"
#include "krblk_int.h"   /* last: its short names are macros */

/* bench jitpool=<n>: set before the first block is built. 65536 (was 16384; a 4x pool ran on the
   console): MSHvSF fights keep more than 16k blocks live and flushed them every ~150 frames (x86, 32 MB code
   area: compiles per 1200 frames 152.9k -> 67.9k). About 17 MB of pool on the console. */
unsigned krblk_pool_blocks = 65536u;

const u32 area_entries[3] = { 0x40000, 0x80000, 0x80000 };   /* = cacheSize of ids 0, 1, 6 */
krblk *pool;                   /* blocks; index 0 is never used ("no block" in the tables) */
u32 pool_used;
/* Slots of discarded blocks taken again (bench jitreuse=0: off, a full pool flushes as before). A discarded
   block is in no table entry (blk_discard clears its own; a mirror is discarded before its entry is taken) and,
   once krppc_reclaim passes it, in no link list nor jump. When the pool is full, blk_sweep lists those slots;
   they are taken before a flush, which comes only when fewer than POOL_BLOCKS / 16 are found
   (a pool of live blocks). The code area is not reused: it still fills and flushes. */
int krblk_pool_reuse = 1;
/* When the sweep of a full pool finds too few free slots (a pool of live blocks: MSHvSF fights flushed
   47-62k live blocks per 600 frames on the console), first discard a window of POOL_BLOCKS / 8 live blocks at
   a cursor that goes round the pool (blk_evict, in pool order), sweep again, and flush only when that still
   finds too few (their links into the window may wait on another thread). Bench jitevict=0: off. */
int krblk_pool_evict = 1;
static u32 evict_at = 1;
static u32 *pool_free;
static u32 pool_nfree;
u32 *table[2][3];              /* per CPU and area: pool index of the block that starts at that entry */
static u16 *pages[2][3];              /* per CPU and area: live blocks that hold an entry of that page */
u8 area_of_id[9];              /* interpreter table id -> KRBLK_AREA_*, or KRBLK_AREA_NONE */
u32 krblk_flush_gen;                  /* counts flushes: pool indices from before are void */
u8 krblk_codepg[2][0x1000];

#if KR_MEASURE
/* F5 measurement (krwhy.h): the cause of the discards under way, the write that caused them, the cause of the next flush */
int why_cause = KRW_DISC_OTHER, why_flush = KRW_F_EXT, why_in_notify;
krwhy_write why_w;
#endif

//////////////////////////////////////////////////////////////////////////////

/* takes the place of every function of a discarded block: PC stays, so the block loop leaves before it. The
   loop had already made its test and cleared doNotInterrupt for this entry: krblk_stopped tells it to go on
   from the table without testing again (the flag that let it pass may be gone). */
int krblk_stopped;
static void FASTCALL blk_stop(SH2_struct *sh)
{
   (void)sh;
   krblk_stopped = 1;
   krblk_stats[KRBLK_ST_STOPPED]++;
}

//////////////////////////////////////////////////////////////////////////////

void blk_pages(const krblk *b, int add)
{
   u32 p;
   u16 *pg = pages[b->cpu][b->area];
   for (p = b->idx >> KRBLK_PAGE_SHIFT; p <= (b->end - 1) >> KRBLK_PAGE_SHIFT; p++)
      pg[p] += add;
}

void blk_discard(krblk *b)
{
   u32 *slot;
   int i;

   if (b->dead)
      return;
   b->dead = 1;
#if KR_MEASURE
   if (UNLIKELY(krwhy_on) && b->code)
      krwhy_discarded(b->cpu, b->area, b->idx, b->end, b->pc, why_cause, why_in_notify ? &why_w : NULL);
#endif
   if (krblk_revive && b->code)
      krblk_i_revive_note(b);
   for (i = 0; i < b->n; i++)
      b->fn[i] = blk_stop;
   slot = &table[b->cpu][b->area][b->idx];
   if (*slot == (u32)(b - pool))
      *slot = 0;
   blk_pages(b, -1);
   if (b->code)
      krppc_discarded(b);
   krblk_stats[KRBLK_ST_DISCARDED]++;
}

void krblk_flush_all(void)
{
   u32 i;
   int c, a;
   const uint64_t krl_t0 = krl_on ? krl_now() : 0;

   if (!pool)
      return;
   if (UNLIKELY(krhot_on))
      krhot_fold_all();   /* block hotness: the counters of the blocks that go */
#if KR_MEASURE
   if (UNLIKELY(krwhy_on))
      krwhy_flushed(why_flush);
   why_flush = KRW_F_EXT;
#endif
   for (i = 1; i < pool_used; i++)
   {
      krblk *b = &pool[i];
      int k;
      KRL_TALLY(KRL_C_LIVE_AT_FLUSH, !b->dead);
      for (k = 0; k < b->n; k++)
         b->fn[k] = blk_stop;
      b->dead = 1;
   }
   krblk_i_revive_forget();   /* the code area is emptied: nothing to revive */
   pool_used = 1;
   pool_nfree = 0;
   krblk_flush_gen++;
   for (c = 0; c < 2; c++)
      for (a = 0; a < 3; a++)
      {
         memset(table[c][a], 0, area_entries[a] * sizeof(u32));
         memset(pages[c][a], 0, ((area_entries[a] >> KRBLK_PAGE_SHIFT) + 1) * sizeof(u16));
      }
   krppc_reset();
   krblk_stats[KRBLK_ST_FLUSHES]++;
   if (krl_t0)
      krl_acc[KRL_JIT_FLUSH] += krl_now() - krl_t0;
}

void blk_free(void)
{
   int c, a;
   free(pool);
   free(pool_free);
   pool = NULL;
   pool_free = NULL;
   pool_used = 0;
   pool_nfree = 0;
   krblk_flush_gen++;
   for (c = 0; c < 2; c++)
      for (a = 0; a < 3; a++)
      {
         free(table[c][a]);
         free(pages[c][a]);
         table[c][a] = NULL;
         pages[c][a] = NULL;
      }
   krppc_reset();
}

static int blk_alloc(void)
{
   int c, a;
   pool = (krblk *)malloc(POOL_BLOCKS * sizeof(krblk));
   pool_free = (u32 *)malloc(POOL_BLOCKS * sizeof(u32));
   if (!pool || !pool_free)
   {
      free(pool);
      free(pool_free);
      pool = NULL;
      pool_free = NULL;
      return -1;
   }
   pool_nfree = 0;
   for (c = 0; c < 2; c++)
      for (a = 0; a < 3; a++)
      {
         table[c][a] = (u32 *)calloc(area_entries[a], sizeof(u32));
         pages[c][a] = (u16 *)calloc((area_entries[a] >> KRBLK_PAGE_SHIFT) + 1, sizeof(u16));
         if (!table[c][a] || !pages[c][a])
         {
            blk_free();
            return -1;
         }
      }
   pool_used = 1;
   return 0;
}

//////////////////////////////////////////////////////////////////////////////

/* A hook was written into entry idx of the interpreter's table id of CPU cpu: discard that CPU's blocks
   that hold the entry. A block holds at most KRBLK_MAX_INSNS + 1 entries, so only starts close below. */
void krblk_touch(int cpu, int id, u32 idx)
{
   const int area = area_of_id[id];
   const u32 *t;
   u32 s, first;

   if (area == KRBLK_AREA_NONE)
      return;
   if (area != KRBLK_AREA_BIOS)
      krblk_codepg[area - 1][idx >> 7] |= (u8)(KRBLK_PG_CODE_M << cpu);   /* a hook, or decode again: either way not a plain data page */
   if (!pool)
      return;
   if (LIKELY(pages[cpu][area][idx >> KRBLK_PAGE_SHIFT] == 0))
      return;
   krblk_stats[KRBLK_ST_TOUCH_HITS]++;
#if KR_MEASURE
   if (UNLIKELY(krwhy_on))
   {
      const opcode_func e = krblk_interp.code[cpu][id][idx];
      why_cause = why_in_notify ? why_w.src : e == krblk_interp.out_of_int ? KRW_H_RETSET : e == krblk_interp.decode ? KRW_H_RETCLR : KRW_H_INT;
   }
#endif
   t = table[cpu][area];
   first = idx > KRBLK_MAX_INSNS ? idx - KRBLK_MAX_INSNS : 0;
   for (s = first; s <= idx; s++)
      if (t[s])
      {
         krblk *b = &pool[t[s]];
         if (b->end > idx)
         {
            KRL_TALLY(KRL_C_DISC_TOUCH, !b->dead);
            blk_discard(b);
         }
      }
   WHY_CAUSE(KRW_DISC_OTHER);
}

void krblk_decoded(int cpu, int id, u32 idx)
{
   const int area = area_of_id[id];
   if (area == KRBLK_AREA_LWRAM || area == KRBLK_AREA_HWRAM)
      krblk_codepg[area - 1][idx >> 7] |= (u8)(KRBLK_PG_CODE_M << cpu);
}

//////////////////////////////////////////////////////////////////////////////

/* the pool is full: list the slots of discarded blocks that can take a new block (krppc_reclaim) */
static void blk_sweep(void)
{
   u32 i;

   KRL_TALLY(KRL_C_POOL_SWEEPS, 1);
   pool_nfree = 0;
   for (i = pool_used - 1; i >= 1; i--)
      if (pool[i].dead && krppc_reclaim(&pool[i]))
      {
         pool[i].swept = 1;   /* its links are gone from the lists, its jumps left as they were: never revived */
         pool_free[pool_nfree++] = i;
      }
}

/* krblk_pool_evict: discard the live blocks of the next window of the pool, as a write into them would */
static void blk_evict(void)
{
   u32 n = POOL_BLOCKS / 8, i = evict_at;

   KRL_TALLY(KRL_C_POOL_EVICTS, 1);
   while (n--)
   {
      if (i >= pool_used)
         i = 1;
      if (!pool[i].dead)
      {
         KRL_TALLY(KRL_C_POOL_EVICTED, 1);
         WHY_CAUSE(KRW_EVICT);
         blk_discard(&pool[i]);
         WHY_CAUSE(KRW_DISC_OTHER);
      }
      i++;
   }
   evict_at = i;
}


/* the block of CPU cpu at PC, built when the entries there are handlers; NULL when the entry at PC must be
   called through the table */
krblk *blk_build(SH2_struct *sh, int area, u32 idx, u32 pc)
{
   opcode_func *code;
   const u32 mask = area_entries[area] - 1;
   const int cpu = sh->isslave;
   krblk *b;
   u32 *slot, at;
   int n = 0;
   u8 f = 0;

   if (!pool && blk_alloc() != 0)
      return NULL;
   code = krblk_interp.code[cpu][area == KRBLK_AREA_BIOS ? 0 : area == KRBLK_AREA_LWRAM ? 1 : 6];
   if (krblk_revive)
   {
      krblk *g = blk_revive(cpu, area, idx, pc, code, mask);
      if (g)
         return g;
   }
   if (pool_used >= POOL_BLOCKS && pool_nfree == 0)
   {
      if (krblk_pool_reuse)
         blk_sweep();
      if (krblk_pool_reuse && krblk_pool_evict && pool_nfree < POOL_BLOCKS / 16)
      {
         blk_evict();
         blk_sweep();
      }
      if (pool_nfree < POOL_BLOCKS / 16)
      {
         KRL_TALLY(KRL_C_FLUSH_POOL, 1);
         WHY_FLUSH(KRW_F_POOL);
         krblk_flush_all();
      }
   }
   at = pool_nfree ? pool_free[pool_nfree - 1] : pool_used;
   b = &pool[at];
   while (n < KRBLK_MAX_INSNS && idx + n <= mask)
   {
      const u16 w = raw_word(area, idx + n);
      const opcode_func e = code[idx + n];
      if (e != opcodeTable[w])
         break;   /* a hook, or a handler of a word that is no longer there: through the table */
      b->fn[n] = e;
      b->insn[n] = w;
      n++;
      f = krblk_flags[w];
      if (f & KRBLK_END)
         break;
   }
   if (n == 0)
      return NULL;
   slot = &table[cpu][area][idx];
   if (*slot)   /* the same entries through another mirror of PC */
   {
      KRL_TALLY(KRL_C_DISC_MIRROR, !pool[*slot].dead);
      WHY_CAUSE(KRW_MIRROR);
      blk_discard(&pool[*slot]);
      WHY_CAUSE(KRW_DISC_OTHER);
   }
   if (pool_nfree)
   {
      pool_nfree--;
      KRL_TALLY(KRL_C_POOL_REUSED, 1);
   }
   else
      pool_used++;
   *slot = at;
   b->pc = pc;
   b->idx = idx;
   b->end = idx + n;
   b->dslot = 0;
   if ((f & KRBLK_DELAY) && b->end <= mask)
   {
      b->dslot = raw_word(area, b->end);
      b->end++;
   }
   b->n = (u16)n;
   b->cpu = (u8)cpu;
   b->area = (u8)area;
   b->dead = 0;
   b->nocomp = 0;
   b->code = NULL;
   b->in_head = 0;
   b->loopcls = 0;
   b->watch = 0;
   b->swept = 0;
   memset(b->link, 0, sizeof(b->link));
   blk_pages(b, 1);
   krblk_stats[KRBLK_ST_BUILT]++;
   return b;
}

/* the block at pc if it is built, without building one (the ledger, the profiler, the tests) */
krblk *blk_peek(SH2_struct *sh, u32 pc)
{
   const u32 id = krblk_interp.id[(pc >> 20) & 0xFFF];
   const int area = area_of_id[id];
   u32 o;
   if (area == KRBLK_AREA_NONE || !pool)
      return NULL;
   o = table[sh->isslave][area][(pc >> 1) & krblk_interp.mask[id]];
   return o && pool[o].pc == pc ? &pool[o] : NULL;
}


/* tests (wiiu/tests/krppc): the block a lookup of pc on that CPU finds now, NULL when it would build one */
krblk *krblk_at(SH2_struct *sh, u32 pc) { return blk_peek(sh, pc); }

u32 krblk_pool_used(void) { return pool_used; }

krblk *krblk_pool_base(u32 *bytes)
{
   if (bytes)
      *bytes = POOL_BLOCKS * sizeof(krblk);
   return pool;
}

void krblk_discard(krblk *b)
{
   KRL_TALLY(KRL_C_DISC_OTHER, !b->dead);
   blk_discard(b);
}
