/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Warm-vs-cold replay of hot recompiled SH-2 blocks: the contract is in krreplay.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "sh2core.h"
#include "krblk.h"
#include "krppc.h"
#include "krhot.h"
#include "krprobe.h"
#include "krreplay.h"
#ifdef __wut__
#include <coreinit/time.h>
#endif

#ifdef KRONOS_SH2PPC

extern u32 lastHWRamBankCol, lastLWRamBankCol;   /* memory.c: the open row of each Work RAM */

int krreplay_cap;

#define MAXB 128
#define R_WARM 200
#define R_COLD 30
#define R_ALL 8
enum { ST_WARM, ST_ICOLD, ST_L1COLD, ST_COLD, ST_N };
static const char *const st_name[ST_N] = { "warm", "icold", "l1cold", "cold" };
static const int st_reps[ST_N] = { R_WARM, R_COLD, R_COLD, R_ALL };

typedef struct
{
   krblk blk;            /* the copy that is compiled and replayed (first: its dead byte is read by its code) */
   u32 key;
   int have;
   u64 entries, insns;   /* in game (krhot), at the arm point */
   sh2regs_struct regs;
   u32 cycles, ira, rowh, rowl;
   s16 bdepth;
   u8 abus;
} rcap;

static rcap *cap;        /* MAXB + 1 records; [MAXB] is the null block */
static int ncap, ngot;
static uint64_t tot_insns, tot_entries;
#define HSIZE 512
static short hidx[HSIZE];

static u32 hslot(u32 key)
{
   return ((key >> 1) * 2654435761u) >> 23;   /* 9 bits */
}

static int find(u32 key)
{
   u32 h = hslot(key), i;
   for (i = 0; i < HSIZE; i++, h = (h + 1) & (HSIZE - 1))
   {
      if (hidx[h] < 0)
         return -1;
      if (cap[hidx[h]].key == key)
         return hidx[h];
   }
   return -1;
}

int krreplay_arm(int n)
{
   const krhot_pc *top[MAXB];
   int i, k;

   krreplay_cap = 0;
   ncap = ngot = 0;
   if (n > MAXB)
      n = MAXB;
   if (!cap && !(cap = (rcap *)calloc(MAXB + 1, sizeof(rcap))))
      return 0;
   tot_insns = krhot_total(&tot_entries);
   k = krhot_top(top, n);
   for (i = 0; i < HSIZE; i++)
      hidx[i] = -1;
   for (i = 0; i < k; i++)
   {
      rcap *c = &cap[ncap];
      u32 h = hslot(top[i]->key);
      memset(c, 0, sizeof(*c));
      c->key = top[i]->key;
      c->entries = top[i]->entries;
      c->insns = top[i]->x ? top[i]->x : top[i]->entries * (top[i]->n + top[i]->ds);
      while (hidx[h] >= 0)
         h = (h + 1) & (HSIZE - 1);
      hidx[h] = (short)ncap++;
   }
   if (ncap)
   {
      krblk_flush_all();   /* nothing linked: the next entry of every block comes through the dispatcher */
      krreplay_cap = 1;
   }
   return ncap;
}

void krreplay_capture(SH2_struct *sh, const void *bv)
{
   const krblk *b = (const krblk *)bv;
   const int i = find((b->pc & ~1u) | b->cpu);
   rcap *c;

   if (i < 0 || cap[i].have)
      return;
   c = &cap[i];
   c->blk = *b;
   c->blk.dead = 0;
   c->blk.nocomp = 0;
   c->blk.code = NULL;
   c->blk.in_head = 0;
   memset(c->blk.link, 0, sizeof(c->blk.link));
   c->regs = sh->regs;
   c->cycles = sh->cycles;
   c->abus = sh->isAccessingCPUBUS;
   c->bdepth = sh->branchDepth;
   c->ira = sh->interruptReturnAddress;
   c->rowh = lastHWRamBankCol;
   c->rowl = lastLWRamBankCol;
   c->have = 1;
   if (++ngot == ncap)
      krreplay_cap = 0;
}

/* ---- the replays ---- */

static u32 tick(void)
{
#ifdef __wut__
   return (u32)OSGetTick();
#else
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return (u32)((u64)t.tv_sec * 1000000000ull + (u64)t.tv_nsec);
#endif
}

static u8 l1buf[64 << 10] __attribute__((aligned(64)));
static u8 *bigbuf;
static volatile u32 sink;

static void read_buf(const u8 *p, u32 n)
{
   u32 a = 0, q;
   for (q = 0; q < n; q += 32)
      a += *(const volatile u32 *)(p + q);
   sink += a;
}

static void icache_out(const void *code, u32 bytes)
{
#ifdef __wut__
   const u8 *p = (const u8 *)code;
   u32 q;
   for (q = 0; q < bytes; q += 32)
      __asm__ volatile("icbi 0,%0" : : "r"(p + q) : "memory");
   __asm__ volatile("sync\n\tisync" : : : "memory");
#else
   (void)code;
   (void)bytes;
#endif
}

static void put(const rcap *c, SH2_struct *sh)
{
   sh->regs = c->regs;
   sh->cycles = c->cycles;
   sh->target_cycles = c->cycles > 0xF0000000u ? 0xFFFFFFFFu : c->cycles + 0x0FFFFFFFu;   /* no loop test fails */
   sh->isAccessingCPUBUS = c->abus;
   sh->branchDepth = c->bdepth;
   sh->interruptReturnAddress = c->ira;
   sh->doNotInterrupt = 0;
   lastHWRamBankCol = c->rowh;
   lastLWRamBankCol = c->rowl;
}

static u64 ppc_count(void)
{
#ifdef KRPPC_SIM
   return krppc_sim_count[0];
#else
   return 0;
#endif
}

/* one replay at step st: ticks, exit PC, SH-2 cycles */
static u32 run1(rcap *c, SH2_struct *sh, u32 words, int st, u32 *pc, u32 *cyc)
{
   u32 t0, t1;
   put(c, sh);
   if (st != ST_WARM)
      icache_out(c->blk.code, words * 4);
   if (st == ST_L1COLD)
      read_buf(l1buf, sizeof(l1buf));
   else if (st == ST_COLD && bigbuf)
      read_buf(bigbuf, 4u << 20);
   t0 = tick();
   krppc_run(sh, &c->blk);
   t1 = tick();
   *pc = sh->regs.PC;
   *cyc = sh->cycles - c->cycles;
   return t1 - t0;
}

static int cmp_u32(const void *a, const void *b)
{
   const u32 x = *(const u32 *)a, y = *(const u32 *)b;
   return x < y ? -1 : x > y;
}

static u32 median(u32 *v, int n)
{
   if (n <= 0)
      return 0;
   qsort(v, n, sizeof(u32), cmp_u32);
   return v[n / 2];
}

typedef struct
{
   u32 words, pc, cyc, med[ST_N], unstable;
   u64 ppc;   /* x86 simulator: PowerPC instructions of one warm replay */
   int ok;    /* 1 timed; 0 not captured; -1 compile; -2 device access; -3 never stable */
} rres;

static void replay_one(rcap *c, rres *r)
{
   static u32 v[R_WARM];
   SH2_struct *sh = c->blk.cpu ? SSH2 : MSH2;
   u64 plain0, oc0, dev0, plain1, oc1, dev1, p0;
   u32 pc, cyc;
   int st, k, n;

   memset(r, 0, sizeof(*r));
   if (!c->have)
      return;
   if (krppc_compile_copy(sh, &c->blk, &r->words) != 1)
   {
      r->ok = -1;
      return;
   }
   /* trial: the reference exit, and no device access */
   krp_mem_kinds(&plain0, &oc0, &dev0);
   krp_on = 1;
   run1(c, sh, r->words, ST_WARM, &r->pc, &r->cyc);
   krp_on = 0;
   krp_mem_kinds(&plain1, &oc1, &dev1);
   (void)plain0;
   (void)plain1;
   (void)oc0;
   (void)oc1;
   if (dev1 != dev0)
   {
      r->ok = -2;
      return;
   }
   p0 = ppc_count();
   run1(c, sh, r->words, ST_WARM, &pc, &cyc);   /* warm-up (and the simulator's instruction count) */
   r->ppc = ppc_count() - p0;
   for (st = 0; st < ST_N; st++)
   {
      n = 0;
      for (k = 0; k < st_reps[st]; k++)
      {
         const u32 t = run1(c, sh, r->words, st, &pc, &cyc);
         if (pc != r->pc || cyc != r->cyc)
            r->unstable++;
         else
            v[n++] = t;
      }
      r->med[st] = median(v, n);
      if (!n)
      {
         r->ok = -3;
         return;
      }
   }
   r->ok = 1;
}

void krreplay_run(const char *label, void (*line)(const char *))
{
   static rres res[MAXB + 1];
   sh2regs_struct keep[2];
   u32 keep_cyc[2], keep_tgt[2], keep_rowh = lastHWRamBankCol, keep_rowl = lastLWRamBankCol;
   char l[400];
   const char *unit;
   double scale;
   u64 we = 0, wi = 0, sum[ST_N] = { 0 }, ins_all = 0;
   int i, st, done = 0, cnt[4] = { 0 };
   rcap *nul;
   rres *rn;

   krreplay_cap = 0;
   if (!cap || !ncap)
   {
      snprintf(l, sizeof(l), "REPLAY %s none (jitreplay=<n> needs hot=1 and an arm point inside the run)", label);
      line(l);
      return;
   }
#ifdef __wut__
   unit = "cyc";
   scale = 20.0;   /* core cycles per time-base tick */
#else
   unit = "ns";
   scale = 1.0;
#endif
   if (!bigbuf)
      bigbuf = (u8 *)malloc(4u << 20);
   if (bigbuf)
      memset(bigbuf, 1, 4u << 20);
   keep[0] = MSH2->regs;
   keep[1] = SSH2->regs;
   keep_cyc[0] = MSH2->cycles;
   keep_cyc[1] = SSH2->cycles;
   keep_tgt[0] = MSH2->target_cycles;
   keep_tgt[1] = SSH2->target_cycles;
   krblk_flush_all();
#ifdef KRPPC_SIM
   krppc_sim_region(0x51000000u, (MAXB + 1) * sizeof(rcap), cap, KRPPC_SIMR_BYTES);   /* the copies' dead bytes */
#endif
   /* the null block: one nop at the first captured block's PC, with its snapshot */
   nul = &cap[MAXB];
   for (i = 0; i < ncap && !cap[i].have; i++)
      ;
   if (i < ncap)
   {
      *nul = cap[i];
      nul->blk.n = 1;
      nul->blk.insn[0] = 0x0009;
      nul->blk.fn[0] = opcodeTable[0x0009];
      nul->blk.end = nul->blk.idx + 1;
      nul->blk.dslot = 0;
      nul->blk.code = NULL;
   }
   rn = &res[MAXB];
   replay_one(nul, rn);
   snprintf(l, sizeof(l), "REPLAY %s null ok=%d words=%u warm=%.0f icold=%.0f l1cold=%.0f cold=%.0f unit=%s ppc=%llu", label,
            rn->ok, rn->words, rn->med[0] * scale, rn->med[1] * scale, rn->med[2] * scale, rn->med[3] * scale, unit,
            (unsigned long long)rn->ppc);
   line(l);
   for (i = 0; i < ncap; i++)
   {
      rcap *c = &cap[i];
      rres *r = &res[i];
      double net[ST_N];
      replay_one(c, r);
      cnt[r->ok == 1 ? 0 : r->ok == 0 ? 1 : r->ok == -2 ? 2 : 3]++;
      for (st = 0; st < ST_N; st++)
         net[st] = r->ok == 1 && rn->ok == 1 ? ((double)r->med[st] - (double)rn->med[st]) * scale : 0.0;
      snprintf(l, sizeof(l), "REPLAY %s blk %d %s pc=%08x n=%u ok=%d words=%u ent=%llu ins=%llu exit=%08x shcyc=%u "
               "warm=%.0f icold=%.0f l1cold=%.0f cold=%.0f unstable=%u ppc=%llu", label, i + 1, (c->key & 1) ? "s" : "m",
               (unsigned)(c->key & ~1u), c->blk.n, r->ok, r->words, (unsigned long long)c->entries,
               (unsigned long long)c->insns, (unsigned)r->pc, (unsigned)r->cyc, net[0], net[1], net[2], net[3], r->unstable,
               (unsigned long long)r->ppc);
      line(l);
      ins_all += c->insns;
      if (r->ok == 1 && rn->ok == 1)
      {
         done++;
         we += c->entries;
         wi += c->insns;
         for (st = 0; st < ST_N; st++)
            sum[st] += (u64)(net[st] > 0 ? net[st] : 0) * c->entries;
      }
   }
   snprintf(l, sizeof(l), "REPLAY %s sum picked=%d timed=%d not_captured=%d device=%d other=%d share_picked=%.1f%% "
            "share_timed=%.1f%% per_insn warm=%.1f icold=%.1f l1cold=%.1f cold=%.1f per_entry warm=%.0f icold=%.0f "
            "l1cold=%.0f cold=%.0f unit=%s", label, ncap, done, cnt[1], cnt[2], cnt[3],
            tot_insns ? 100.0 * ins_all / tot_insns : 0.0, tot_insns ? 100.0 * wi / tot_insns : 0.0,
            wi ? (double)sum[0] / wi : 0.0, wi ? (double)sum[1] / wi : 0.0, wi ? (double)sum[2] / wi : 0.0,
            wi ? (double)sum[3] / wi : 0.0, we ? (double)sum[0] / we : 0.0, we ? (double)sum[1] / we : 0.0,
            we ? (double)sum[2] / we : 0.0, we ? (double)sum[3] / we : 0.0, unit);
   line(l);
   /* the machine as the run left it (as far as the replays touched it) */
   krblk_flush_all();
   MSH2->regs = keep[0];
   SSH2->regs = keep[1];
   MSH2->cycles = keep_cyc[0];
   SSH2->cycles = keep_cyc[1];
   MSH2->target_cycles = keep_tgt[0];
   SSH2->target_cycles = keep_tgt[1];
   lastHWRamBankCol = keep_rowh;
   lastLWRamBankCol = keep_rowl;
   ncap = 0;
}

#else
int krreplay_cap;
int krreplay_arm(int n) { (void)n; return 0; }
void krreplay_capture(struct SH2_struct_s *sh, const void *b) { (void)sh; (void)b; }
void krreplay_run(const char *label, void (*line)(const char *)) { (void)label; (void)line; }
#endif
