/*  Wii U port of Kronos: the measurement hooks of the SH-2 to PowerPC recompiler (krppc_meas.h): the tag and profile
    meta of every word, and the code that measurement adds to the stubs and blocks (profiler, hotness, ledger).
    KR_MEASURE=0 leaves out all but the simulator's part.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

#include "krppc_int.h"

#ifdef MEAS_META

void krppc_meas_word(u32 insn)
{
   J.tags[J.P] = (u8)J.tag;
   J.pmeta[J.P] = (u16)(J.pcur | ((J.tag & 7) << 8));
#if KR_MEASURE
   /* profile code map only (not the simulator's tags): a cycle add (addi / add r29,r29,...) gets part 5 */
   if (J.prof && (((insn >> 26) == 14 && ((insn >> 21) & 31) == 29 && ((insn >> 16) & 31) == 29) ||
                  ((insn >> 26) == 31 && ((insn >> 1) & 0x3FF) == 266 && ((insn >> 21) & 31) == 29 &&
                   ((insn >> 16) & 31) == 29)))
      J.pmeta[J.P] = (u16)(J.pcur | (5 << 8));
#else
   (void)insn;
#endif
#ifdef KRPPC_SIM
   J.kinds[J.P] = J.kcur;
   J.kcur &= 0x7FFF;
#endif
}

#endif

#if KR_MEASURE

u32 m0cnt[2];

/* block hotness (krhot.h): a counter for blocks of the pool */
u32 *krppc_meas_hot(const krblk *b)
{
   u32 bytes;
   const krblk *pool = krblk_pool_base(&bytes);
   return pool && b >= pool && b < pool + bytes / sizeof(krblk) ? (u32 *)krhot_bind((uint32_t)(b - pool), b) : NULL;
}

/* the sampler finds the call / memory stubs' saved LR in this frame */
void krppc_meas_stub_frame(void)
{
   const u32 sp = A((void *)&krprof_gen_sp);
   ppc_lis(XF, HA16(sp));
   ppc_stw(1, XF, LO16(sp));
}

void krppc_meas_map_stubs(void)
{
   const u32 st[KRPS_N] = { stub_run, stub_exit_pc, stub_call, stub_mem[0][1], J.P };
   krprof_map_stubs(st);
}

/* the word at var = v / += by */
static void put_word(u32 var, u32 v)
{
   const int x = rget(X11), f = rget(XF);
   li32(x, v);
   ppc_lis(f, HA16(var));
   ppc_stw(x, f, LO16(var));
   rput2(x, f);
}

static void add_word(u32 var, int by)
{
   const int x = rget(X11), f = rget(XF);
   ppc_lis(f, HA16(var));
   ppc_lwz(x, f, LO16(var));
   ppc_addi(x, x, by);
   ppc_stw(x, f, LO16(var));
   rput2(x, f);
}

void krppc_meas_entry(const krblk *b)
{
   TAG(STUB);
   if (J.prof & 2)   /* profile marker (bench profmark=1): the block's word index, for a sampler without the PC (Cemu) */
      put_word(A((void *)&krprof_blk), J.org);
   if (J.hot)        /* block hotness: the block's entry counter */
      add_word(J.hot, 1);
   if (J.prof)       /* the guest instruction count of the CPU: this block's instructions per entry */
      add_word(A((void *)&krprof_gi[b->cpu ? 1 : 0]), b->n);
}

/* an exit records its site and cause on the way out */
void krppc_meas_exit(int cause)
{
   put_word(A((void *)&krprof_exit), (J.org + J.P) | ((u32)cause << 24));
}

/* ledger: collapses, iterations */
void krppc_meas_count_loop(int cnt)
{
   const int f = rget(XF), z = rget(X0);
   lis_addr(f, A(m0cnt));
   ppc_lwz(z, f, 0);
   ppc_addi(z, z, 1);
   ppc_stw(z, f, 0);
   ppc_lwz(z, f, 4);
   ppc_add(z, z, cnt);
   ppc_stw(z, f, 4);
   rput2(f, z);
}

void krppc_meas_fold(void)
{
   KRL_TALLY(KRL_C_LOOP_RUNS, m0cnt[0]);
   KRL_TALLY(KRL_C_LOOP_ITERS, m0cnt[1]);
   m0cnt[0] = m0cnt[1] = 0;
}

#endif
