/*  Wii U port of Kronos: the SH-2 block cache core (SH2CORE_KRONOS_BLOCK). The rules are in krblk.h.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause). It follows the
    block cache of our Yabause Wii U port (sh2_ppc/sh2blk.c there), rewritten for Kronos's interpreter tables.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh2core.h"
#include "memory.h"
#include "yabause.h"
#include "krblk.h"
#include "krppc.h"
#include "krprof.h"
#include "krledger.h"
#include "krprobe.h"
#include "krloop.h"
#ifdef KRONOS_SCHED
#include "krsched.h"   /* the span scheduler (wiiu/sched): watch the pages busy-wait loops poll */
#endif

u8 krblk_flags[0x10000];
u32 krblk_stats[8];

/* bench jitpool=<n>: set before the first block is built. 65536 (was 16384; a 4x pool ran on the
   console): MSHvSF fights keep more than 16k blocks live and flushed them every ~150 frames (x86, 32 MB code
   area: compiles per 1200 frames 152.9k -> 67.9k). About 17 MB of pool on the console. */
unsigned krblk_pool_blocks = 65536u;
#define POOL_BLOCKS krblk_pool_blocks

static const u32 area_entries[3] = { 0x40000, 0x80000, 0x80000 };   /* = cacheSize of ids 0, 1, 6 */
static krblk *pool;                   /* blocks; index 0 is never used ("no block" in the tables) */
static u32 pool_used;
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
static u32 *table[2][3];              /* per CPU and area: pool index of the block that starts at that entry */
static u16 *pages[2][3];              /* per CPU and area: live blocks that hold an entry of that page */
static u8 area_of_id[9];              /* interpreter table id -> KRBLK_AREA_*, or KRBLK_AREA_NONE */
u32 krblk_flush_gen;                  /* counts flushes: pool indices from before are void */
u8 krblk_codepg[2][0x1000];
int krblk_on;

//////////////////////////////////////////////////////////////////////////////

/* takes the place of every function of a discarded block: PC stays, so the block loop leaves before it. The
   loop had already made its test and cleared doNotInterrupt for this entry: krblk_stopped tells it to go on
   from the table without testing again (the flag that let it pass may be gone). */
static int krblk_stopped;
static void FASTCALL blk_stop(SH2_struct *sh)
{
   (void)sh;
   krblk_stopped = 1;
   krblk_stats[KRBLK_ST_STOPPED]++;
}

static INLINE u16 raw_word(int area, u32 idx)
{
   switch (area)
   {
   case KRBLK_AREA_BIOS: return T2ReadWord(BiosRom, (idx << 1) & 0x7FFFF);
   case KRBLK_AREA_LWRAM: return T2ReadWord(LowWram, (idx << 1) & 0xFFFFF);
   default: return T2ReadWord(HighWram, (idx << 1) & 0xFFFFF);
   }
}

//////////////////////////////////////////////////////////////////////////////

static void blk_pages(const krblk *b, int add)
{
   u32 p;
   u16 *pg = pages[b->cpu][b->area];
   for (p = b->idx >> KRBLK_PAGE_SHIFT; p <= (b->end - 1) >> KRBLK_PAGE_SHIFT; p++)
      pg[p] += add;
}

static void blk_discard(krblk *b)
{
   u32 *slot;
   int i;

   if (b->dead)
      return;
   b->dead = 1;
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
   for (i = 1; i < pool_used; i++)
   {
      krblk *b = &pool[i];
      int k;
      KRL_TALLY(KRL_C_LIVE_AT_FLUSH, !b->dead);
      for (k = 0; k < b->n; k++)
         b->fn[k] = blk_stop;
      b->dead = 1;
   }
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

static void blk_free(void)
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
         pool_free[pool_nfree++] = i;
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
         blk_discard(&pool[i]);
      }
      i++;
   }
   evict_at = i;
}

/* the block of CPU cpu at PC, built when the entries there are handlers; NULL when the entry at PC must be
   called through the table */
static krblk *blk_build(SH2_struct *sh, int area, u32 idx, u32 pc)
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
      blk_discard(&pool[*slot]);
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
   memset(b->link, 0, sizeof(b->link));
   blk_pages(b, 1);
   krblk_stats[KRBLK_ST_BUILT]++;
   return b;
}

static INLINE krblk *blk_lookup(SH2_struct *sh, u32 pc)
{
   const u32 id = krblk_interp.id[(pc >> 20) & 0xFFF];
   const int area = area_of_id[id];
   u32 idx, o;

   if (area == KRBLK_AREA_NONE)
      return NULL;
   idx = (pc >> 1) & krblk_interp.mask[id];
   if (LIKELY(pool != NULL) && (o = table[sh->isslave][area][idx]) != 0)
   {
      krblk *b = &pool[o];
      if (LIKELY(b->pc == pc))
         return b;
      krblk_stats[KRBLK_ST_PC_MISMATCH]++;
   }
   return blk_build(sh, area, idx, pc);
}

//////////////////////////////////////////////////////////////////////////////

/* ---- ledger (wiiu/measure/krledger.h): busy-wait slices, measurement only ---- */

/* the block at pc if it is built, without building one */
static krblk *blk_peek(SH2_struct *sh, u32 pc)
{
   const u32 id = krblk_interp.id[(pc >> 20) & 0xFFF];
   const int area = area_of_id[id];
   u32 o;
   if (area == KRBLK_AREA_NONE || !pool)
      return NULL;
   o = table[sh->isslave][area][(pc >> 1) & krblk_interp.mask[id]];
   return o && pool[o].pc == pc ? &pool[o] : NULL;
}


static int krblk_test;   /* core 11: discard one running block in 61 after its first entry (tests the stop path) */

/* profiler (krprof.h): a quantum starts; if it starts at a busy-wait loop (krloop_is_idle), its key pc | cpu, and the
   loop's poll addresses (krloop_scan, the registers now) the first time the loop is seen */
static u32 prof_q_begin(SH2_struct *sh, u32 *pc0, u32 *c0)
{
   krblk *b = blk_peek(sh, sh->regs.PC);
   u32 key;
   krprof_q_begin();
   *pc0 = sh->regs.PC;
   *c0 = sh->cycles;
   if (!b || (b->loopcls ? b->loopcls : (b->loopcls = (u8)krloop_class(b))) != 2)
      return 0;
   key = (b->pc & ~1u) | (u32)(sh->isslave ? 1 : 0);
   if (!krprof_loop_known(key))
   {
      krloop_info fi;
      u32 a[4], fl = 0;
      int i, k, na = 0;
      if (krloop_scan(b, &fi))
      {
         fl |= fi.dt != 16 ? 1 : 0;
         fl |= (u32)fi.nload << 4;
         for (i = 0; i < fi.nload && na < 4; i++)
         {
            u32 x = 0;
            for (k = 0; k < fi.load[i].nop; k++)
               x += krloop_value(sh, &fi.load[i].op[k]);
            a[na++] = x;
         }
      }
      else
         fl |= 2;   /* not one krloop_scan follows: no addresses */
      krprof_loop_note(key, b->n, a, na, fl);
   }
   return key;
}

/* the interpreter's loop (SH2KronosInterpreterExec), a block at a time */
static FASTCALL void krblk_exec(SH2_struct *sh, u32 cycles)
{
   static u32 inject;
   u32 pend = 0, pend_gen = 0;   /* the link record compiled code left by, and the flush generation then */
   uint64_t krl_t0 = 0;          /* ledger: this slice's time (one slice in 16 per CPU, scaled), cycles, busy-wait */
   static u32 krl_n[2];
   u32 krl_pc0 = 0, krl_c0 = 0, krp_c0 = 0;
   int krl_idle = 0;
   u32 prof_key = 0, prof_pc0 = 0, prof_c0 = 0;

   if (krl_on && (krl_n[sh->isslave ? 1 : 0]++ & 15) == 0)
      krl_t0 = krl_now();
   sh->target_cycles = sh->cycles + cycles;
   if (UNLIKELY(krl_t0))   /* ledger: the interrupt check at the slice entry */
   {
      const uint64_t ti = krl_now();
      SH2HandleInterrupts(sh);
      krl_acc[KRL_SL_INT] += (krl_now() - ti) * 16;
   }
   else
      SH2HandleInterrupts(sh);
   if (UNLIKELY(krprof_on))   /* profiler (krprof.h): quanta whole in a busy-wait loop, the loop's poll addresses */
      prof_key = prof_q_begin(sh, &prof_pc0, &prof_c0);
   if (krl_on && krl_t0)   /* the busy-wait test on the timed slices only (it costs about as much as the timing) */
   {
      krblk *b0 = blk_peek(sh, sh->regs.PC);
      krl_pc0 = sh->regs.PC;
      krl_c0 = sh->cycles;
      krl_idle = b0 && krloop_is_idle(b0);
   }
   while (sh->cycles < sh->target_cycles || sh->doNotInterrupt)
   {
      u32 pc;
      krblk *b;
      const opcode_func *f, *end;

dispatch:
      if (UNLIKELY(krppc_pending) && krppc_drain())
      {
         KRL_TALLY(KRL_C_FLUSH_OTHER, 1);
         krblk_flush_all();   /* too many blocks discarded by another thread: everything goes */
         pend = 0;
      }
      pc = sh->regs.PC;
      sh->doNotInterrupt = 0;
      b = blk_lookup(sh, pc);
#ifdef KRONOS_SCHED
      if (UNLIKELY(kr_sched == 2) && b && !b->watch && kr_watch_poll)
         krsched_watch_loop(sh, b);   /* the pages a busy-wait loop polls */
#endif
      if (UNLIKELY(!b))
      {
         const u32 id = krblk_interp.id[(pc >> 20) & 0xFFF];
         krblk_stats[KRBLK_ST_TABLE_CALLS]++;
         pend = 0;
         if (UNLIKELY(krl_t0 | krp_on))   /* ledger (timed slices) / event counters */
         {
            const uint64_t tt = krl_t0 ? krl_now() : 0;
            const u32 c0 = sh->cycles;
            krblk_interp.code[sh->isslave][id][(pc >> 1) & krblk_interp.mask[id]](sh);
            if (krl_t0)
               krl_acc[KRL_SL_TBL] += (krl_now() - tt) * 16;
            if (krp_on)
               krp_block(sh, pc, 1, -1, c0, sh->cycles);
         }
         else
            krblk_interp.code[sh->isslave][id][(pc >> 1) & krblk_interp.mask[id]](sh);
         continue;
      }
      if (krppc_active && !b->nocomp)
      {
         if (!b->code)
         {
            int c;
            KRL_TALLY(KRL_C_COMPILES, 1);
            KRL_TIME(KRL_JIT_COMPILE, c = krppc_compile(sh, b));
            if (c == 0)
            {
               KRL_TALLY(KRL_C_FLUSH_CC, 1);
               krblk_flush_all();   /* the code cache is full: everything goes */
               goto dispatch;
            }
            if (c < 0)
               b->nocomp = 1;
         }
         if (b->code)
         {
            if (pend && pend_gen == krblk_flush_gen)
               krppc_link(pend, b);   /* the jump it left by now goes straight to b */
            if (UNLIKELY(krl_t0 | krp_on))   /* ledger (timed slices: generated code) / event counters */
            {
               const uint64_t tg = krl_t0 ? krl_now() : 0;
               if (krp_on)
                  krp_dispatch(sh, pc, b->n);
               pend = krppc_run(sh, b);
               if (krl_t0)
                  krl_acc[KRL_SL_GEN] += (krl_now() - tg) * 16;
            }
            else
               pend = krppc_run(sh, b);   /* back with the loop test still to make */
            if (UNLIKELY(krprof_on))   /* profiler: the exit's site and cause */
               krprof_exit_note(sh->isslave, pend, !(sh->cycles < sh->target_cycles || sh->doNotInterrupt));
            if (krl_on)   /* how generated code came back to the dispatcher */
            {
               KRL_TALLY(KRL_C_GEN_RUNS, 1);
               if (pend)
                  KRL_TALLY(KRL_C_EXIT_UNLINKED, 1);
               else if (!(sh->cycles < sh->target_cycles || sh->doNotInterrupt))
                  KRL_TALLY(KRL_C_EXIT_SLICE, 1);
               else
                  KRL_TALLY(KRL_C_EXIT_OTHER, 1);
            }
            pend_gen = krblk_flush_gen;
            continue;
         }
      }
      pend = 0;
      krblk_stats[KRBLK_ST_RUNS]++;
      f = b->fn;
      end = f + b->n;
      krp_c0 = sh->cycles;
      if (UNLIKELY(krp_on))
         krp_enter(sh, b->pc, b->n, b->loopcls ? b->loopcls : (b->loopcls = (u8)krloop_class(b)), krp_c0);
      for (;;)
      {
         (*f++)(sh);
         pc += 2;
         if (UNLIKELY(krblk_test) && f == b->fn + 1 && ++inject % 61 == 0)
            blk_discard(b);
         if (sh->regs.PC != pc || f == end)
            break;
         if (!(sh->cycles < sh->target_cycles || sh->doNotInterrupt))
         {
            if (UNLIKELY(krp_on))
               krp_block(sh, b->pc, b->n, b->loopcls ? b->loopcls : (b->loopcls = (u8)krloop_class(b)), krp_c0, sh->cycles);
            goto out;
         }
         sh->doNotInterrupt = 0;
      }
      if (UNLIKELY(krp_on))   /* event counters: the block's exact cycles (this core runs every block from here) */
         krp_block(sh, b->pc, b->n, b->loopcls ? b->loopcls : (b->loopcls = (u8)krloop_class(b)), krp_c0, sh->cycles);
      if (UNLIKELY(krblk_stopped))
      {
         krblk_stopped = 0;   /* the test passed and doNotInterrupt was cleared for the entry at PC */
         goto dispatch;
      }
   }
out:
   if (UNLIKELY(krprof_on))
      krprof_q_end(prof_key, prof_key && sh->regs.PC == prof_pc0, sh->cycles - prof_c0);
   sh->target_cycles = 0;
   if (krl_on && krl_t0)   /* sampled slices, everything scaled by 16 (counters per window, so the scale cancels) */
   {
      const uint64_t dt = (krl_now() - krl_t0) * 16;
      const u32 dc = sh->cycles - krl_c0;
      const int s = sh->isslave ? 1 : 0;
      krl_acc[KRL_SH2_M + s] += dt;
      KRL_TALLY(KRL_C_SLICES_M + s, 16);
      KRL_TALLY(KRL_C_CYC_M + s, (u64)dc * 16);
      if (krl_idle && sh->regs.PC == krl_pc0)   /* the whole slice in the busy-wait loop */
      {
         krl_acc[KRL_IDLE_M + s] += dt;
         KRL_TALLY(KRL_C_IDLE_SLICES_M + s, 16);
         KRL_TALLY(KRL_C_IDLE_CYC_M + s, (u64)dc * 16);
      }
   }
}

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

//////////////////////////////////////////////////////////////////////////////

/* SH2WriteNotify calls this for each CPU in turn. The interpreter's version notifies both CPUs from each
   call and the address twice (two mirrors that index the same entry); the entries it leaves are these. */
static void krblk_write_notify_body(SH2_struct *context, u32 start, u32 length);
static void krblk_write_notify(SH2_struct *context, u32 start, u32 length)
{
   static u32 n;
   if (UNLIKELY(krl_on) && (n++ & 15) == 0)   /* ledger: one call in 16 timed, scaled */
   {
      const uint64_t t0 = krl_now();
      krblk_write_notify_body(context, start, length);
      krl_acc[KRL_NOTIFY] += (krl_now() - t0) * 16;
      return;
   }
   krblk_write_notify_body(context, start, length);
}

int kr_wn_filter = 1;

/* write-notify filter (krblk.h): would the notify of [start, start + length) change either CPU's table? It visits the
   halfwords start, start + 2, ... below start + length, as the body does: per 256-byte page of Work RAM one tag
   test, elsewhere (BIOS, other fetch areas, the cache data array) the entries themselves. */
static INLINE int entry_live(int id, u32 a)
{
   const u32 idx = (a >> 1) & krblk_interp.mask[id];
   const opcode_func e0 = krblk_interp.code[0][id][idx], e1 = krblk_interp.code[1][id][idx];
   return (e0 != krblk_interp.out_of_int && e0 != krblk_interp.decode) ||
          (e1 != krblk_interp.out_of_int && e1 != krblk_interp.decode);
}

int krblk_notify_needed(u32 start, u32 length)
{
   const int top = start >> 29;
   u32 a, end;

   if (top == 0x0 || top == 0x1)
      start &= 0x1FFFFFFF;
   else if (top != 0x6)
      return 0;
   end = start + length;
   for (a = start; a < end;)
   {
      const int id = krblk_interp.id[(a >> 20) & 0xFFF];
      const u32 pend = (a | 0xFF) + 1;
      if (id == 1 || id == 6)
      {
         const u8 tag = krblk_codepg[id == 1 ? 0 : 1][(a >> 8) & 0xFFF];
         if (tag & KRBLK_PG_CODE)
            return 1;
         /* (a watched-page hook would go here, on the KRBLK_PG_WATCH_* bits of tag) */
         a += ((pend - a + 1) >> 1) << 1;   /* the first visited halfword on the next page */
      }
      else
      {
         const u32 stop = pend < end ? pend : end;
         for (; a < stop; a += 2)
            if (entry_live(id, a))
               return 1;
      }
   }
   return 0;
}

static void krblk_write_notify_body(SH2_struct *context, u32 start, u32 length)
{
   const int cpu = context->isslave;
   const int top = start >> 29;
   u32 i;

   if (krl_on)
   {
      KRL_TALLY(KRL_C_NOTIFY_CALLS, 1);
      KRL_TALLY(KRL_C_NOTIFY_HALFWORDS, (length + 1) / 2);
   }
   if (top == 0x0 || top == 0x1)
      start &= 0x1FFFFFFF;
   else if (top != 0x6)
      return;
   for (i = 0; i < length; i += 2)
   {
      const u32 a = start + i;
      const int id = krblk_interp.id[(a >> 20) & 0xFFF];
      const u32 idx = (a >> 1) & krblk_interp.mask[id];
      opcode_func *e = &krblk_interp.code[cpu][id][idx];
      if (*e != krblk_interp.out_of_int && *e != krblk_interp.decode)
      {
         *e = krblk_interp.decode;
         krblk_touch(cpu, id, idx);
         if (krl_on)
            KRL_TALLY(KRL_C_NOTIFY_HITS, 1);
      }
   }
}

//////////////////////////////////////////////////////////////////////////////

static void flags_init(void)
{
   int i;
   for (i = 0; i < 0x10000; i++)
   {
      u8 f = 0;
      const int hi = i >> 12, lo8 = i & 0xFF, lo4 = i & 0xF;
      if ((i & 0xFF00) == 0x8900 || (i & 0xFF00) == 0x8B00)
         f = KRBLK_END;                                    /* bt bf */
      else if ((i & 0xFF00) == 0x8D00 || (i & 0xFF00) == 0x8F00)
         f = KRBLK_END | KRBLK_DELAY;                      /* bt/s bf/s */
      else if (hi == 0xA || hi == 0xB)
         f = KRBLK_END | KRBLK_DELAY;                      /* bra bsr */
      else if (hi == 0x0 && (lo8 == 0x23 || lo8 == 0x03))
         f = KRBLK_END | KRBLK_DELAY;                      /* braf bsrf */
      else if (hi == 0x4 && (lo8 == 0x2B || lo8 == 0x0B))
         f = KRBLK_END | KRBLK_DELAY;                      /* jmp jsr */
      else if (i == 0x000B || i == 0x002B)
         f = KRBLK_END | KRBLK_DELAY;                      /* rts rte */
      else if ((i & 0xFF00) == 0xC300 || i == 0x001B)
         f = KRBLK_END;                                    /* trapa sleep */
      else if (hi == 0x4 && (lo8 == 0x0E || lo8 == 0x07))
         f = KRBLK_END;                                    /* ldc Rm,SR  ldc.l @Rm+,SR */
      (void)lo4;
      krblk_flags[i] = f;
   }
}

static int krblk_init(void)
{
   int i;
   int ret = SH2KronosInterpreterInit();   /* the tables, all entries back to decode */

   if (ret != 0)
      return ret;
   /* as the interpreter does for its own id only: "bra ." spends the rest of the slice */
   opcodeTable[0xAFFE] = SH2InfiniteLoop;
   memset(krblk_codepg, 0, sizeof(krblk_codepg));   /* every entry is decode again */
#ifdef KRONOS_SCHED
   krsched_reset();   /* no watched pages, no loops seen */
#endif
   krblk_on = 1;
   for (i = 0; i < 9; i++)
      area_of_id[i] = KRBLK_AREA_NONE;
   area_of_id[0] = KRBLK_AREA_BIOS;
   area_of_id[1] = KRBLK_AREA_LWRAM;
   area_of_id[6] = KRBLK_AREA_HWRAM;
   flags_init();
   krblk_test = SH2Core->id == SH2CORE_KRONOS_BLOCK_TEST;
   krblk_flush_all();
   krppc_init();
   memset(krblk_stats, 0, sizeof(krblk_stats));
   return 0;
}

static void krblk_deinit(void)
{
   krblk_on = 0;
   SH2KronosInterpreterDeInit();
   blk_free();
}

//////////////////////////////////////////////////////////////////////////////

void SH2KronosInterpreterGetRegisters(SH2_struct *context, sh2regs_struct *regs);
u32 SH2KronosInterpreterGetGPR(SH2_struct *context, int num);
u32 SH2KronosInterpreterGetSR(SH2_struct *context);
u32 SH2KronosInterpreterGetGBR(SH2_struct *context);
u32 SH2KronosInterpreterGetVBR(SH2_struct *context);
u32 SH2KronosInterpreterGetMACH(SH2_struct *context);
u32 SH2KronosInterpreterGetMACL(SH2_struct *context);
u32 SH2KronosInterpreterGetPR(SH2_struct *context);
u32 SH2KronosInterpreterGetPC(SH2_struct *context);
void SH2KronosInterpreterSetRegisters(SH2_struct *context, const sh2regs_struct *regs);
void SH2KronosInterpreterSetGPR(SH2_struct *context, int num, u32 value);
void SH2KronosInterpreterSetSR(SH2_struct *context, u32 value);
void SH2KronosInterpreterSetGBR(SH2_struct *context, u32 value);
void SH2KronosInterpreterSetVBR(SH2_struct *context, u32 value);
void SH2KronosInterpreterSetMACH(SH2_struct *context, u32 value);
void SH2KronosInterpreterSetMACL(SH2_struct *context, u32 value);
void SH2KronosInterpreterSetPR(SH2_struct *context, u32 value);
void SH2KronosInterpreterSetPC(SH2_struct *context, u32 value);

static void krblk_notify_interrupt(SH2_struct *context)
{
   krblk_interp.notify_interrupt(context);
}

#define KRBLK_IFACE(name, id, title) \
SH2Interface_struct name = { \
   id, title, krblk_init, krblk_deinit, SH2KronosInterpreterReset, krblk_exec, \
   SH2KronosInterpreterExecSave,   /* bus blocked: the interpreter's own, from memory, with register copies */ \
   SH2KronosInterpreterTestExec, \
   SH2KronosInterpreterGetRegisters, SH2KronosInterpreterGetGPR, SH2KronosInterpreterGetSR, SH2KronosInterpreterGetGBR, \
   SH2KronosInterpreterGetVBR, SH2KronosInterpreterGetMACH, SH2KronosInterpreterGetMACL, SH2KronosInterpreterGetPR, \
   SH2KronosInterpreterGetPC, \
   SH2KronosInterpreterSetRegisters, SH2KronosInterpreterSetGPR, SH2KronosInterpreterSetSR, SH2KronosInterpreterSetGBR, \
   SH2KronosInterpreterSetVBR, SH2KronosInterpreterSetMACH, SH2KronosInterpreterSetMACL, SH2KronosInterpreterSetPR, \
   SH2KronosInterpreterSetPC, SH2KronosIOnFrame, \
   krblk_notify_interrupt, krblk_write_notify, SH2KronosInterpreterAddCycles, SH2KronosUpdateInterruptReturnHandling \
};
KRBLK_IFACE(SH2KronosBlock, SH2CORE_KRONOS_BLOCK, "SH2 block cache")
KRBLK_IFACE(SH2KronosBlockTest, SH2CORE_KRONOS_BLOCK_TEST, "SH2 block cache, test of the stop path")
#ifdef KRONOS_SH2PPC
KRBLK_IFACE(SH2KronosPPC, SH2CORE_KRONOS_PPC, "SH2 PowerPC recompiler")
KRBLK_IFACE(SH2KronosPPCTest, SH2CORE_KRONOS_PPC_TEST, "SH2 PowerPC recompiler, test of the stop path")
#endif
