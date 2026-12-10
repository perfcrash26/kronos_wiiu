/*  Wii U port of Kronos: the code area of the SH-2 to PowerPC recompiler on hosts that are not the Wii U (krppc.c).
    The generated PowerPC code lives in plain memory and runs in the simulator of krppc_sim.c: the made-up address
    map (code, stack, Work RAM, context, the variables generated code reads), the per-word tags, kinds and owners
    of the cost measure and the event counters (krppc_probe_fold), the emulation-thread test and the call of the
    entry stub through the simulator.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

/* (the system headers before krppc_int.h, whose short names are macros) */
#if !defined(__wut__)
#include <pthread.h>
#endif
#include "krppc_int.h"

#ifndef BACKEND_WIIU

void krppc_set_host(const krppc_host_ops *ops) { (void)ops; }

#define SIM_CODE_BASE  0x30000000u
#define SIM_POOL_BASE  0x40000000u   /* room for a 65536-block pool of 64-bit krblk (~27 MB; 0x24000000 is taken) */
#define SIM_STACK_BASE 0x25000000u
#define SIM_HW_BASE    0x20000000u
#define SIM_LW_BASE    0x21000000u
#define SIM_VARS_BASE  0x24000000u
#define SIM_ROWHW_BASE 0x24100000u
#define SIM_ROWLW_BASE 0x24200000u
#define SIM_CODEPG_BASE 0x24300000u
#define SIM_STOP_BASE  0x24400000u
#define SIM_M0CNT_BASE 0x24500000u
#define SIM_PROF_BASE  0x24600000u   /* profiler: krprof_exit, krprof_blk, krprof_gen_sp, krprof_gi */
#define SIM_CTX_BASE   0x10000000u

static u32 sim_stack[0x1000];
static void *sim_ctx[2];
static krblk *sim_pool;
static u8 *sim_hw, *sim_lw;

static void sim_sync(void)
{
   u32 bytes;
   krblk *p = krblk_pool_base(&bytes);

   if (p != sim_pool)
      krppc_sim_region(SIM_POOL_BASE, bytes, sim_pool = p, KRPPC_SIMR_BYTES);
   if (sim_hw != HighWram)
      krppc_sim_region(SIM_HW_BASE, 0x100000, sim_hw = HighWram, KRPPC_SIMR_T2);
   if (sim_lw != LowWram)
      krppc_sim_region(SIM_LW_BASE, 0x100000, sim_lw = LowWram, KRPPC_SIMR_T2);
}

static u32 sim_ctx_addr(SH2_struct *sh)
{
   const int i = sh->isslave;

   if (sim_ctx[i] != sh)
   {
      sim_ctx[i] = sh;
      krppc_sim_region(SIM_CTX_BASE + i * 0x01000000u, sizeof(SH2_struct), sh, KRPPC_SIMR_CTX);
   }
   return SIM_CTX_BASE + i * 0x01000000u;
}

u32 A(const void *p) { return krppc_sim_addr(p); }
u32 fn_addr(void *fn, int sig) { return krppc_sim_fn(fn, sig); }
void mem_sync(void) { sim_sync(); }

static u8 *cc_tags;
static u16 *cc_kinds;   /* event counters: J.kinds per word of the code area, 0x4000 on a block's first word */
static u32 *cc_owner;   /* the block a word belongs to: pc | cpu, 0 for the stubs */
#if !defined(__wut__)
static pthread_t cc_thread;   /* the thread that made the code cache: the one that runs the emulation */
#endif

int cc_alloc(void)
{
#if !defined(__wut__)
   cc_thread = pthread_self();   /* (cc_ready, the first compile: the emulation thread) */
#endif
   vars_init();
   {   /* KRPPC_SIM_CC_MB=<n>: the code area of the console (32) or Cemu (16) instead of 8 MB (for pool-size counts) */
      const char *e = getenv("KRPPC_SIM_CC_MB");
      const unsigned mb = e && atoi(e) > 0 && atoi(e) <= 32 ? (unsigned)atoi(e) : 8u;
      cc_words = (mb << 20) / 4;
   }
   cc_host = (u32 *)malloc(cc_words * 4);
   cc_tags = (u8 *)calloc(cc_words, 1);
   cc_kinds = (u16 *)calloc(cc_words, sizeof(u16));
   cc_owner = (u32 *)calloc(cc_words, sizeof(u32));
   if (!cc_host || !cc_tags || !cc_kinds || !cc_owner)
      return -1;
   krppc_sim_tags = cc_tags;
   krppc_sim_owner = cc_owner;
   krppc_sim_words = cc_words;
   cc_base = SIM_CODE_BASE;
   krppc_sim_region(SIM_CODE_BASE, cc_words * 4, cc_host, KRPPC_SIMR_CODE);
   krppc_sim_region(SIM_STACK_BASE, sizeof(sim_stack), sim_stack, KRPPC_SIMR_STACK);
   krppc_sim_region(SIM_VARS_BASE + SIM_VARS_OFF, VARS_BYTES, vars, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_ROWHW_BASE, 4, &lastHWRamBankCol, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_ROWLW_BASE, 4, &lastLWRamBankCol, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_CODEPG_BASE, sizeof(krblk_codepg), krblk_codepg, KRPPC_SIMR_BYTES);
   krppc_sim_region(SIM_STOP_BASE, 1, &krppc_stop, KRPPC_SIMR_BYTES);
   krppc_sim_region(SIM_M0CNT_BASE, sizeof(m0cnt), m0cnt, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_PROF_BASE, 4, (void *)&krprof_exit, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_PROF_BASE + 0x100, 4, (void *)&krprof_blk, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_PROF_BASE + 0x200, 4, (void *)&krprof_gen_sp, KRPPC_SIMR_WORDS);
   krppc_sim_region(SIM_PROF_BASE + 0x300, 8, (void *)krprof_gi, KRPPC_SIMR_WORDS);
   krprof_map_area(SIM_CODE_BASE, cc_words, STUB_WORDS);
   vars[0] = SIM_HW_BASE;
   vars[1] = SIM_LW_BASE;
   vars[2] = SIM_ROWHW_BASE;
   return 0;
}

void cc_commit(u32 org, const u32 *src, int n)
{
   KRL_TALLY(KRL_C_COMMITS, 1);
   KRL_TALLY(KRL_C_COMMIT_WORDS, (u32)n);
   memcpy(cc_host + org, src, n * 4);
   if (src == J.buf)
   {
      int i;
      memcpy(cc_tags + org, J.tags, n);
      memcpy(cc_kinds + org, J.kinds, n * sizeof(u16));
      for (i = 0; i < n; i++)
         cc_owner[org + i] = org >= STUB_WORDS && J.b ? ((J.b->pc & ~1u) | J.b->cpu) : 0;
      if (org >= STUB_WORDS && n)
         cc_kinds[org] |= 0x4000;
      if (krprof_on && org >= STUB_WORDS && J.b)   /* profiler: the code map */
         krprof_map_add(org, (u32)n, (J.b->pc & ~1u) | J.b->cpu, J.pmeta, (u32)J.b->n);
   }
}

/* event counters: the simulator's per-word counts into krprobe's per-block / per-kind sums (before the code
   area is reset, and for the report) */
void krppc_probe_fold(void)
{
   u32 w;
   if (!krppc_sim_wcount || cc_state != 1)
      return;
   for (w = STUB_WORDS; w < cc_used; w++)
      if (cc_owner[w] && (krppc_sim_wcount[w] | krppc_sim_wstub[w] | krppc_sim_wcall[w]))
         krp_jit_word(cc_owner[w], cc_kinds[w] & 0xFF, (cc_kinds[w] & 0x8000) != 0, (cc_kinds[w] & 0x4000) != 0,
                      krppc_sim_wcount[w], krppc_sim_wstub[w], krppc_sim_wcall[w]);
   memset(krppc_sim_wcount, 0, cc_words * sizeof(u32));
   memset(krppc_sim_wstub, 0, cc_words * sizeof(u32));
   memset(krppc_sim_wcall, 0, cc_words * sizeof(u32));
   krp_jit_mem(0, 0, krppc_sim_mem[0][0]);
   krp_jit_mem(0, 1, krppc_sim_mem[0][1]);
   krp_jit_mem(1, 0, krppc_sim_mem[1][0]);
   krp_jit_mem(1, 1, krppc_sim_mem[1][1]);
   memset(krppc_sim_mem, 0, sizeof(krppc_sim_mem));
}

#if !defined(__wut__)
int other_thread(void) { return !pthread_equal(pthread_self(), cc_thread); }
#else
int other_thread(void) { return 0; }
#endif

u32 krppc_host_run(SH2_struct *sh, krblk *b)
{
   return krppc_sim_run(cc_base + stub_run * 4, sim_ctx_addr(sh), (u32)(uintptr_t)b->code, 0);
}

#endif
