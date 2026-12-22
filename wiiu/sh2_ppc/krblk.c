/*  Wii U port of Kronos: the SH-2 block cache core (SH2CORE_KRONOS_BLOCK). The rules are in krblk.h. This file:
    lookup, the dispatcher (krblk_exec), init and the SH2Interface; the pool, F5 revive and the write notify are
    krblk_pool.c, krblk_revive.c and krblk_notify.c (krblk_int.h).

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
#include "krhot.h"
#include "krreplay.h"
#include "krflow.h"
#include "krlock.h"
#include "krwhy.h"     /* F5 measurement: why a block is compiled (bench why=) */
#ifdef KRONOS_SCHED
#include "krsched.h"   /* the span scheduler (wiiu/sched): watch the pages busy-wait loops poll */
#endif
#include "krblk_int.h"   /* last: its short names are macros */

u8 krblk_flags[0x10000];
u32 krblk_stats[8];
int krblk_on;

#if KR_MEASURE
/* the words a block was built from, its length and PC (F5: would its old code do) */
static u32 why_hash(const krblk *b)
{
   u32 h = 2166136261u ^ b->pc, i;
   for (i = 0; i < b->n; i++)
      h = (h ^ b->insn[i]) * 16777619u;
   h = (h ^ b->dslot ^ ((u32)b->n << 16)) * 16777619u;
   return h ? h : 1;
}
#else
#endif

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

/* the dispatcher's measurement state for one slice: the ledger (one slice in 16 per CPU timed, scaled: its start time,
   PC, cycles, whether it starts in a busy-wait loop) and the profiler's quantum */
typedef struct
{
   uint64_t krl_t0;
   u32 krl_pc0, krl_c0;
   int krl_idle;
   u32 prof_key, prof_pc0, prof_c0;
} exec_meas;

/* krblk_exec's parts (INLINE: always inlined, the dispatcher's hot path) */

/* the slice's start: its target, the interrupt check, the measurement's start */
static INLINE void exec_begin(SH2_struct *sh, u32 cycles, exec_meas *m)
{
   static u32 krl_n[2];

   memset(m, 0, sizeof(*m));
   if (krl_on && (krl_n[sh->isslave ? 1 : 0]++ & 15) == 0)
      m->krl_t0 = krl_now();
   sh->target_cycles = sh->cycles + cycles;
   if (UNLIKELY(m->krl_t0))   /* ledger: the interrupt check at the slice entry */
   {
      const uint64_t ti = krl_now();
      SH2HandleInterrupts(sh);
      krl_acc[KRL_SL_INT] += (krl_now() - ti) * 16;
   }
   else
      SH2HandleInterrupts(sh);
   if (UNLIKELY(krprof_on))   /* profiler (krprof.h): quanta whole in a busy-wait loop, the loop's poll addresses */
      m->prof_key = prof_q_begin(sh, &m->prof_pc0, &m->prof_c0);
   if (krl_on && m->krl_t0)   /* the busy-wait test on the timed slices only (it costs about as much as the timing) */
   {
      krblk *b0 = blk_peek(sh, sh->regs.PC);
      m->krl_pc0 = sh->regs.PC;
      m->krl_c0 = sh->cycles;
      m->krl_idle = b0 && krloop_is_idle(b0);
   }
}

/* no block at pc: the table entry (a hook) runs, as the interpreter runs it */
static INLINE void exec_table_call(SH2_struct *sh, u32 pc, uint64_t krl_t0)
{
   const u32 id = krblk_interp.id[(pc >> 20) & 0xFFF];

   krblk_stats[KRBLK_ST_TABLE_CALLS]++;
   if (UNLIKELY(krhot_on))   /* block hotness, exact mode: a table call (hook) */
      krhot_note_table(sh, pc);
   if (UNLIKELY(krflow_on))   /* control flow at block ends (krflow.h) */
      krflow_note_table(sh, pc);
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
}

/* b compiled; 0 when the code area was full and everything went (the dispatcher starts again) */
static INLINE int exec_compile(SH2_struct *sh, krblk *b)
{
   int c;
   KRL_TALLY(KRL_C_COMPILES, 1);
   KRL_TIME(KRL_JIT_COMPILE, c = krppc_compile(sh, b));
   if (c == 0)
   {
      KRL_TALLY(KRL_C_FLUSH_CC, 1);
      WHY_FLUSH(KRW_F_CC);
      krblk_flush_all();   /* the code cache is full: everything goes */
      return 0;
   }
   if (c < 0)
      b->nocomp = 1;
#if KR_MEASURE
   else if (UNLIKELY(krwhy_on))
      krwhy_compiled(b->cpu, b->area, b->idx, b->end, b->pc, why_hash(b));
#endif
   return 1;
}

/* b's generated code runs (the jump the last one left by, pend, linked to it first); the link record it left by */
static INLINE u32 exec_generated(SH2_struct *sh, krblk *b, u32 pc, u32 pend, u32 pend_gen, uint64_t krl_t0)
{
   if (pend && pend_gen == krblk_flush_gen)
      krppc_link(pend, b);   /* the jump it left by now goes straight to b */
   if (UNLIKELY(krreplay_cap))   /* measurement (krreplay.h): snapshot of the first entry of a picked block */
      krreplay_capture(sh, b);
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
      krprof_exit_note(sh->isslave, pend == KRPPC_REC_JUMP ? 0 : pend, !(sh->cycles < sh->target_cycles || sh->doNotInterrupt));
   if (krl_on)   /* how generated code came back to the dispatcher */
   {
      KRL_TALLY(KRL_C_GEN_RUNS, 1);
      if (pend && pend != KRPPC_REC_JUMP)
         KRL_TALLY(KRL_C_EXIT_UNLINKED, 1);
      else if (!(sh->cycles < sh->target_cycles || sh->doNotInterrupt))
         KRL_TALLY(KRL_C_EXIT_SLICE, 1);
      else
         KRL_TALLY(KRL_C_EXIT_OTHER, 1);
   }
   return pend;
}

/* exec_handlers: the slice ended inside the block; the block was discarded under it (the dispatcher goes on without
   the loop test, already made); the block ran to its end or left it */
enum { EXEC_OUT, EXEC_DISPATCH, EXEC_NEXT };

/* b runs on the handlers' core: its functions in order with the loop test between any two */
static INLINE int exec_handlers(SH2_struct *sh, krblk *b, u32 pc)
{
   static u32 inject;
   const opcode_func *f, *end;
   u32 krp_c0;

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
         if (UNLIKELY(krhot_on))   /* block hotness, exact mode: the instructions that ran */
            krhot_note(sh, b, (int)(f - b->fn));
         if (UNLIKELY(krflow_on))
            krflow_note(sh, b, (int)(f - b->fn), krp_c0);
         if (UNLIKELY(krp_on))
            krp_block(sh, b->pc, b->n, b->loopcls ? b->loopcls : (b->loopcls = (u8)krloop_class(b)), krp_c0, sh->cycles);
         return EXEC_OUT;
      }
      if (UNLIKELY(krlock_on))
         krlock_point(sh, KRLOCK_INSN);
      sh->doNotInterrupt = 0;
   }
   if (UNLIKELY(krhot_on))   /* block hotness, exact mode: the instructions that ran */
      krhot_note(sh, b, (int)(f - b->fn));
   if (UNLIKELY(krflow_on))   /* control flow at block ends (krflow.h) */
      krflow_note(sh, b, (int)(f - b->fn), krp_c0);
   if (UNLIKELY(krp_on))   /* event counters: the block's exact cycles (this core runs every block from here) */
      krp_block(sh, b->pc, b->n, b->loopcls ? b->loopcls : (b->loopcls = (u8)krloop_class(b)), krp_c0, sh->cycles);
   if (UNLIKELY(krblk_stopped))
   {
      krblk_stopped = 0;   /* the test passed and doNotInterrupt was cleared for the entry at PC */
      return EXEC_DISPATCH;
   }
   return EXEC_NEXT;
}

/* the slice's end: lockstep, profiler, ledger */
static INLINE void exec_end(SH2_struct *sh, const exec_meas *m)
{
   if (UNLIKELY(krlock_on))
      krlock_point(sh, KRLOCK_END);
   if (UNLIKELY(krprof_on))
      krprof_q_end(m->prof_key, m->prof_key && sh->regs.PC == m->prof_pc0, sh->cycles - m->prof_c0);
   sh->target_cycles = 0;
   if (krl_on && m->krl_t0)   /* sampled slices, everything scaled by 16 (counters per window, so the scale cancels) */
   {
      const uint64_t dt = (krl_now() - m->krl_t0) * 16;
      const u32 dc = sh->cycles - m->krl_c0;
      const int s = sh->isslave ? 1 : 0;
      krl_acc[KRL_SH2_M + s] += dt;
      KRL_TALLY(KRL_C_SLICES_M + s, 16);
      KRL_TALLY(KRL_C_CYC_M + s, (u64)dc * 16);
      if (m->krl_idle && sh->regs.PC == m->krl_pc0)   /* the whole slice in the busy-wait loop */
      {
         krl_acc[KRL_IDLE_M + s] += dt;
         KRL_TALLY(KRL_C_IDLE_SLICES_M + s, 16);
         KRL_TALLY(KRL_C_IDLE_CYC_M + s, (u64)dc * 16);
      }
   }
}

/* the interpreter's loop (SH2KronosInterpreterExec), a block at a time */
static FASTCALL void krblk_exec(SH2_struct *sh, u32 cycles)
{
   u32 pend = 0, pend_gen = 0;   /* the link record compiled code left by, and the flush generation then */
   exec_meas m;

   exec_begin(sh, cycles, &m);
   while (sh->cycles < sh->target_cycles || sh->doNotInterrupt)
   {
      u32 pc;
      krblk *b;
      int r;

dispatch:
      if (UNLIKELY(krppc_pending) && krppc_drain())
      {
         KRL_TALLY(KRL_C_FLUSH_OTHER, 1);
         WHY_FLUSH(KRW_F_OTHER);
         krblk_flush_all();   /* too many blocks discarded by another thread: everything goes */
         pend = 0;
      }
      if (UNLIKELY(krlock_on) && krlock_point(sh, KRLOCK_DISPATCH))   /* lockstep (krlock.h); nonzero: no links */
         pend = 0;
      pc = sh->regs.PC;
      sh->doNotInterrupt = 0;
      b = blk_lookup(sh, pc);
#ifdef KRONOS_SCHED
      if (UNLIKELY(kr_sched == 2) && b && !b->watch && kr_watch_poll)
         krsched_watch_loop(sh, b);   /* the pages a busy-wait loop polls */
#endif
      if (UNLIKELY(!b))
      {
         pend = 0;
         exec_table_call(sh, pc, m.krl_t0);
         continue;
      }
      if (krppc_active && !b->nocomp)
      {
         if (!b->code && !exec_compile(sh, b))
            goto dispatch;
         if (b->code)
         {
            pend = exec_generated(sh, b, pc, pend, pend_gen, m.krl_t0);
            pend_gen = krblk_flush_gen;
            continue;
         }
      }
      pend = 0;
      r = exec_handlers(sh, b, pc);
      if (r == EXEC_OUT)
         goto out;
      if (r == EXEC_DISPATCH)
         goto dispatch;
   }
out:
   exec_end(sh, &m);
}

#if KR_MEASURE
/* bench why=<frame>: F5 measurement (krwhy.h) from that frame on */
int krblk_why_start(int from)
{
   if (krwhy_init(area_entries, from) != 0)
      return -1;
   krwhy_on = 1;
   return 0;
}
#endif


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
