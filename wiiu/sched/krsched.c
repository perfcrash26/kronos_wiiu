/*  Wii U port of Kronos: the span scheduler. What it does and the switches are in krsched.h.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh2core.h"
#include "memory.h"
#include "scu.h"
#include "smpc.h"
#include "cs2.h"
#include "yabause.h"
#include "krblk.h"
#include "krloop.h"
#include "krsched.h"
#include "krhooks.h"   /* the ledger, the counters, ScuDmaUnitsLeft */

int kr_sched, kr_sched_q = 64, kr_hot_w, kr_watch_poll = 1;
int kr_watch_once, kr_regcut, kr_wlog, kr_wlog_g = 32, kr_dma_ev;
int kr_cut_armed, kr_cut_cause, kr_hot_left, kr_ic_defer;
uint32_t kr_ic_at, kr_m_c0;
kr_wl_ent kr_wl[KR_WL_MAX];
int kr_wl_n;

/* ---- watched Work RAM pages ----
   The watch bits of the page tags (krblk.h): a CPU watches the pages its busy-wait loops poll (krloop.c: the
   addresses from the registers at the loop's first entry through the dispatcher) and the per-game seed pages.
   Generated stores of the other CPU test the bit (krppc.c pg_mask) and go through C, where kr_after_write cuts the
   master's quantum (a master store into a page the slave watches). */
uint32_t krblk_watch_n[2];

static int watch_tag(u32 addr, u8 **tag)
{
   const u32 a = addr & 0x1FFFFFFF;
   if ((addr >> 29) > 1)
      return 0;
   if (a >= 0x06000000 && a < 0x08000000)
      *tag = &krblk_codepg[1][(a >> 8) & 0xFFF];
   else if (a >= 0x00200000 && a < 0x00300000)
      *tag = &krblk_codepg[0][(a >> 8) & 0xFFF];
   else
      return 0;
   return 1;
}

void krblk_watch_page(int cpu, u32 addr)
{
   u8 *tag;
   const u8 bit = cpu ? KRBLK_PG_WATCH_S : KRBLK_PG_WATCH_M;
   if (!watch_tag(addr, &tag) || (*tag & bit))
      return;
   *tag |= bit;
   krblk_watch_n[cpu ? 1 : 0]++;
   if (kr_sched == 2 && krblk_watch_n[cpu ? 1 : 0] <= 16)
      fprintf(stderr, "WATCH %c page=%08x\n", cpu ? 'S' : 'M', (unsigned)(addr & 0xFFFFFF00));
}

/* kr_watch_once: the loop addresses (pc | cpu) whose poll pages were marked, so a block rebuilt
   after a flush marks nothing again (a full set: mark again) */
#define WONCE_N 1024
static u32 wonce[WONCE_N];
static int wonce_n;

void krsched_reset(void)
{
   krblk_watch_n[0] = krblk_watch_n[1] = 0;
   memset(wonce, 0, sizeof(wonce));
   wonce_n = 0;
}

static int wonce_seen(u32 key)
{
   u32 h = (key * 0x9E3779B1u) >> 22;
   for (;;)
   {
      if (wonce[h] == key)
         return 1;
      if (wonce[h] == 0)
      {
         if (wonce_n >= WONCE_N / 2)
            return 0;
         wonce[h] = key;
         wonce_n++;
         return 0;
      }
      h = (h + 1) & (WONCE_N - 1);
   }
}

void krsched_watch_loop(SH2_struct *sh, krblk *b)
{
   krloop_info fi;
   int i, k;
   b->watch = 1;
   if (!krloop_is_idle(b) || !krloop_scan(b, &fi))
      return;
   if (kr_watch_once && wonce_seen((b->pc & ~1u) | (u32)(sh->isslave ? 1 : 0)))
      return;
   for (i = 0; i < fi.nload; i++)
   {
      u32 a = 0;
      for (k = 0; k < fi.load[i].nop; k++)
         a += krloop_value(sh, &fi.load[i].op[k]);
      krblk_watch_page(sh->isslave, a);
   }
}

/* Per-game settings by product code (the disc's IP header): the quantum and the slave's seed pages (the pages the
   event counters found with >= 0.5 master-slave exchanges per frame). The quantum is 512 cycles for
   NiGHTS, Contra and Sonic R since Exp1 (console: q64 -> q512 +18..+31 %), 128 for MSHvSF (its boot hangs at 256+).
   kr_sched_reseed (krsched.h): back to the seed pages alone (the watched pages and the busy-wait loops seen so far forgotten),
   as a fresh start from a state has them: the player calls it after every state load, so a run from a state marks
   the same pages whether it comes after play or after a fresh start (the bench). */
typedef struct { const char *code; int q; const char *seeds; } kr_game;
static const kr_game kr_games[] = {
   { "MK-81020", 512,   /* NiGHTS into Dreams (U) */
     "s06020400,s06091600,s06091700,s060d0f00,s060d1300,s060d1400,s060d1600,s060d3600,s060e9000,s060e9100,s060e9200,"
     "s060fe300,s060fe400,s060ffc00,s060ffe00,s060fff00" },
   { "T-9507H", 512,   /* Contra: Legacy of War (U) */
     "s06075700,s0607c400,s0607cd00,s0607ce00,s0609df00,s060a0800,s060a0f00,s060d5700,s060d5800,s060e5300,s060e5400,"
     "s060e5500,s060e5600,s060e5700,s060e5800,s060e5900,s060e5a00,s060e5b00,s060e5c00,s060e5d00,s060e5e00,s060e5f00,"
     "s060e6000,s060e6100,s060e6200,s060e6300,s060e6400,s060e6500,s060e6600,s060e6700,s060e6800,s060e6900,s060ef400,"
     "s060ef500,s060ef600,s060ef700,s060ef800,s060ef900,s060efa00,s060efb00,s060efc00,s060efd00,s060efe00,s060eff00,"
     "s060f0000,s060f0100,s060f0200,s060f0300,s060f0400,s060ffc00,s060ffe00,s060fff00" },
   { "MK-81800", 512,   /* Sonic R (U) */
     "s0600b400,s0600b500,s0600b700,s0600b900,s0600bb00,s0600bd00,s0600be00,s0600c200,s0600c300,s0600c900" },
   { "T-1238G", 128,   /* Marvel Super Heroes vs. Street Fighter (J): its boot hangs after the licence screen at
                          q256 and q512 (VDP1/VDP2 still from f2100; the store log and the register and DMA rules do not help), boots at q128 */
     "s06010400,s06012b00,s06017a00" },
};
static const kr_game *kr_game_on;   /* the game kr_sched_game set up, for kr_sched_reseed */

static void kr_seed(const kr_game *g)
{
   const char *s = g->seeds;
   while (*s)
   {
      char *e;
      const int cpu = *s == 's';
      const u32 a = (u32)strtoul(s + 1, &e, 16);
      krblk_watch_page(cpu, a);
      s = *e == ',' ? e + 1 : e;
   }
}

static const kr_game *kr_find(const char *code)
{
   unsigned i;
   if (!code)
      return NULL;
   for (i = 0; i < sizeof(kr_games) / sizeof(kr_games[0]); i++)
   {
      const size_t n = strlen(kr_games[i].code);
      if (!strncmp(code, kr_games[i].code, n) && (!code[n] || code[n] == ' '))
         return &kr_games[i];
   }
   return NULL;
}

const char *kr_sched_game_name(const char *code)
{
   const kr_game *g = kr_find(code);
   return g ? g->code : NULL;
}

int kr_sched_game(const char *code, int q, int m2a)
{
   const kr_game *g = kr_find(code);
   if (!g)
      return 0;
   kr_sched = 2;
   kr_sched_q = q > 0 ? q : g->q;
   kr_watch_once = 1;
   kr_regcut = kr_wlog = kr_dma_ev = m2a ? 1 : 0;
   kr_game_on = g;
   kr_seed(g);
   return kr_sched_q;
}

int kr_sched_auto(const char *code)
{
   return kr_sched_game(code, 0, 1);
}

void kr_sched_reseed(void)
{
   int i;
   for (i = 0; i < 0x1000; i++)
   {
      krblk_codepg[0][i] &= (u8)~(KRBLK_PG_WATCH_M | KRBLK_PG_WATCH_S);
      krblk_codepg[1][i] &= (u8)~(KRBLK_PG_WATCH_M | KRBLK_PG_WATCH_S);
   }
   krblk_watch_n[0] = krblk_watch_n[1] = 0;
   memset(wonce, 0, sizeof(wonce));
   wonce_n = 0;
   if (kr_game_on && kr_sched == 2)
      kr_seed(kr_game_on);
}

void kr_cut(SH2_struct *sh, int cause, u32 after)
{
   const u32 t = sh->cycles + after;
   if ((s32)(sh->target_cycles - t) > 0)
   {
      sh->target_cycles = t;
      KRPLAY_CUT(sh);
   }
   if (!kr_cut_cause)
      kr_cut_cause = cause;
}

/* kr_regcut 1: does a master write of this register need a cut (its effect seen at once by the
   other CPU or as an interrupt)? Not: SMPC (a command's timer starts at the write and only SmpcExec at the deciline
   end, run at the same point either way, moves it), CD command registers (Cs2SetCommandTiming, likewise Cs2Exec),
   VDP2 registers (latched at line events, which end spans), VDP1 erase / frame-buffer registers (frame events), SCU
   DSP / timer / bus registers (ScuExec gets the same cycles either way: a cut only splits its step). Kept: CD HIRQ /
   HIRQMASK (may raise the CD interrupt at once), VDP1 TVMR / PTMR / ENDR (draw start / abort), SCU DMA enable / force
   stop, interrupt mask / status / A-bus acknowledge. */
static int kr_reg_needs_cut(u32 a)
{
   if (a >= 0x00100000 && a < 0x00180000)
      return 0;                                         /* SMPC */
   if (a >= 0x05800000 && a < 0x05900000)
      return (a & 0x3F) >= 0x08 && (a & 0x3F) < 0x10;   /* CD block: HIRQ, HIRQMASK */
   if (a >= 0x05D00000 && a < 0x05E00000)
   {
      const u32 r = a & 0xFE;                           /* VDP1 registers */
      return r == 0x00 || r == 0x04 || r == 0x0C;
   }
   if (a >= 0x05FE0000 && a < 0x05FF0000)
   {
      const u32 r = a & 0xFC;                           /* SCU registers */
      return r == 0x10 || r == 0x30 || r == 0x50 || r == 0x60 || r == 0xA0 || r == 0xA4 || r == 0xA8;
   }
   return 0;                                            /* VDP2 registers */
}

/* kr_wlog: the store log */
static u8 *wl_mem(int low)
{
   return low ? LowWram : HighWram;
}

int kr_before_write(SH2_struct *sh, u32 addr, int size)
{
   u8 *tag, *m;
   kr_wl_ent *e;
   int i;
   if (!kr_wlog || sh != MSH2 || kr_cut_armed != 2 || !yabsys.IsSSH2Running || !watch_tag(addr, &tag) ||
       !(*tag & KRBLK_PG_WATCH_S) || (*tag & KRBLK_PG_CODE) || kr_wl_n >= KR_WL_MAX)
      return 0;
   e = &kr_wl[kr_wl_n];
   e->low = (addr & 0x0F000000) == 0;
   e->addr = addr & 0xFFFFF;
   e->size = (u8)size;
   m = wl_mem(e->low);
   for (i = 0; i < size; i++)
      e->oldb[i] = T2ReadByte(m, (e->addr + i) & 0xFFFFF);
   return 1;
}

void kr_wl_undo(void)
{
   int k, i;
   for (k = kr_wl_n - 1; k >= 0; k--)
   {
      const kr_wl_ent *e = &kr_wl[k];
      u8 *m = wl_mem(e->low);
      KRPLAY_RAM((e->low ? 0x00200000u : 0x06000000u) | e->addr, e->size);
      for (i = 0; i < e->size; i++)
         T2WriteByte(m, (e->addr + i) & 0xFFFFF, e->oldb[i]);
      if (UNLIKELY(krp_on))
         krp_wl(e->addr, e->low, 0, 0);
   }
}

void kr_wl_redo(int k)
{
   const kr_wl_ent *e = &kr_wl[k];
   const u32 ga = (e->low ? 0x00200000u : 0x06000000u) | e->addr;
   u8 *m = wl_mem(e->low), *tag;
   int i;
   KRPLAY_RAM(ga, e->size);
   for (i = 0; i < e->size; i++)
      T2WriteByte(m, (e->addr + i) & 0xFFFFF, e->newb[i]);
   if (UNLIKELY(krp_on))
      krp_wl(e->addr, e->low, 1, e->t);
   /* the slave may have decoded code on this page meanwhile (none when it was logged): its blocks see the store */
   if (watch_tag(ga, &tag) && (*tag & KRBLK_PG_CODE))
      SH2WriteNotify(MSH2, ga, e->size);
}

void kr_after_write(SH2_struct *sh, u32 addr, int logged)
{
   u8 *tag;
   u32 a;
   int cut;
   if (logged)
   {
      kr_wl_ent *e = &kr_wl[kr_wl_n++];
      u8 *m = wl_mem(e->low);
      int i;
      for (i = 0; i < e->size; i++)
         e->newb[i] = T2ReadByte(m, (e->addr + i) & 0xFFFFF);
      e->t = sh->cycles - kr_m_c0;
      return;
   }
   if (watch_tag(addr, &tag))
   {
      if (sh == MSH2 && (*tag & KRBLK_PG_WATCH_S) && kr_cut_armed == 2)
      {
         kr_cut(sh, KR_CUT_WATCH, 0);   /* the slave sees the store at its time, then 32-cycle quanta for a while */
         if (!kr_wlog && kr_hot_left < kr_hot_w)
            kr_hot_left = kr_hot_w;
      }
      return;
   }
   if (sh != MSH2 || !kr_cut_armed || (addr >> 29) > 1)
      return;
   a = addr & 0x1FFFFFFF;
   if (!((a >= 0x00100000 && a < 0x00180000) ||   /* SMPC */
         (a >= 0x05800000 && a < 0x05900000) ||   /* CD block */
         (a >= 0x05D00000 && a < 0x05E00000) ||   /* VDP1 registers */
         (a >= 0x05F80000 && a < 0x05FF0000)))    /* VDP2, SCU registers */
      return;
   cut = !kr_regcut || kr_reg_needs_cut(a);
   if (cut)
      kr_cut(sh, KR_CUT_REG, 0);
   if (UNLIKELY(krp_on))
      krp_regw(a, cut);
}

/* ---- the frame loop ----
   A span is the current deciline (kr_sched 1) or the current deciline and the event-free decilines after it, up to
   the next deciline with a VDP event or the frame's end (kr_sched 2). It runs in quanta of kr_sched_q cycles: the
   master first, then the slave and the SCU for as many cycles as the master got through. The master's quantum may
   end early at a cut (kr_cut); the slave takes a deferred input capture at the master's time of the write. Quanta
   are 32 while an SCU DMA is active (kr_dma_ev 0) or in a hot window. SmpcExec / Cs2Exec run at each deciline's
   end, after the quantum that reaches it (kr_sched 1: quanta end there, so q 32 is the deciline loop exactly). */

static int kr_dec_event(const krsched_frame *f, int d, int line)
{
   return d == f->hblank_out || d == f->hblank_in_it || d == f->hblank_in ||
          ((d == f->vblank_in_it || d == f->vblank_in) && line == yabsys.VBlankLineCount) ||
          ((d == f->vblank_out_it || d == f->vblank_out) && line == yabsys.MaxLineCount - 2);
}

/* kr_wlog: the slave's part of a quantum whose master logged stores into pages the slave watches:
   the stores are undone, then the slave runs to each store's time (cd: the master's cycle bias at the quantum
   start, s: the quantum's length for the others), where the store is redone; a store less than kr_wlog_g cycles
   after the slave's last stop is redone without a run. A deferred input capture is one more such point. Returns the
   pieces run before the last one. */
static int kr_slave_pieces(const krsched_frame *f, int cd, int s)
{
   const int run = yabsys.IsSSH2Running;
   int pos = 0, i = 0, np = 0, ic = kr_ic_defer;
   kr_wl_undo();
   for (;;) {
      const int tl = i < kr_wl_n ? (int)kr_wl[i].t - cd : 0x7FFFFFFF;
      const int ti = ic ? (int)kr_ic_at - cd : 0x7FFFFFFF;
      const int is_ic = ic && ti <= tl;
      int te = is_ic ? ti : tl;
      if (!ic && i >= kr_wl_n)
         break;
      if (te < 0)
         te = 0;
      if (te > s)
         te = s;
      if (run && te > pos && (is_ic || te - pos >= kr_wlog_g)) {
         f->exec_sync(SSH2, te - pos);
         pos = te;
         np++;
      }
      if (is_ic) {
         ic = 0;
         kr_ic_defer = 0;
         KRL_CPU(SSH2);   /* the probe's clock: the slave's time */
         SSH2InputCaptureWriteWord(MSH2, NULL, 0, 0);
         KRL_CPU(NULL);
      } else
         kr_wl_redo(i++);
   }
   if (run && s > pos)
      f->exec_sync(SSH2, s - pos);
   return np;
}

/* kr_dma_ev: cycles until the first active SCU DMA channel's current transfer ends (ScuExec moves
   one unit per cycle), 0 when none is active */
static int kr_dma_left(void)
{
   const scudmainfo_struct *d[3] = { &ScuRegs->dma0, &ScuRegs->dma1, &ScuRegs->dma2 };
   int i, l = 0;
   for (i = 0; i < 3; i++)
      if (d[i]->TransferNumber > 0) {
         int u = (int)ScuDmaUnitsLeft(d[i]);
         if (u < 1)
            u = 1;
         if (!l || u < l)
            l = u;
      }
   return l;
}

/* one quantum of at most n cycles (small: held at 32, 1 SCU DMA, 2 hot window); returns the cycles all ran */
static int kr_quantum(const krsched_frame *f, int n, int small)
{
   const int cd = MSH2->cdiff;
   const int unb = n + cd;
   int s = n, cause = 0, nlog = 0, npieces = 0;
   uint64_t t0 = 0, t1 = 0, t2 = 0, tq = 0, w0 = 0;
   if (UNLIKELY(krp_on))
      krp_slice(n);
#if KR_MEASURE
   if (UNLIKELY(krl_on)) {   /* ledger: the loop's parts in one quantum of 16 (krledger.h KRL_LP_*) */
      static u32 krl_lp_n;
      tq = krl_now();
      w0 = krl_acc[KRL_SCSP_WAIT];
      krl_samp = (krl_lp_n++ & 15) == 0;
      if (krl_samp)
         t0 = tq;
   }
#endif
   KRL_PHASE(KRL_SH2);   /* the profiler's sampler (krprof.h): the quantum's parts */
   KRL_PHASE(KRL_SH2_M);
   if (unb > 0) {
      const u32 c0 = MSH2->cycles;
      int ran;
      kr_m_c0 = c0;
      kr_cut_cause = 0;
      kr_cut_armed = kr_sched == 2 ? (n > f->min_step ? 2 : 1) : 0;   /* 32-cycle quanta: no watch cuts */
      KRL_CPU(MSH2);
      SH2Exec(MSH2, unb);
      KRL_CPU(NULL);
      kr_cut_armed = 0;
      ran = (int)(MSH2->cycles - c0);
      if (kr_cut_cause && ran < unb) {   /* cut: the others run to the master's time */
         s = ran - cd;
         if (s < 0)
            s = 0;
         MSH2->cdiff = cd + s - ran;
         cause = kr_cut_cause;
      } else
         MSH2->cdiff = unb - ran;
   } else
      MSH2->cdiff += n;
   if (t0)
      t1 = krl_now();
   KRL_PHASE(KRL_SH2_S);
   if (UNLIKELY(kr_wl_n)) {   /* logged stores (and an input capture) at their times */
      nlog = kr_wl_n;
      npieces = kr_slave_pieces(f, cd, s);
      kr_wl_n = 0;
   } else if (UNLIKELY(kr_ic_defer)) {
      int s1 = (int)kr_ic_at - cd;
      if (s1 < 0)
         s1 = 0;
      if (s1 > s)
         s1 = s;
      if (yabsys.IsSSH2Running && s1 > 0)
         f->exec_sync(SSH2, s1);
      kr_ic_defer = 0;
      KRL_CPU(SSH2);   /* the probe's clock: the slave's time */
      SSH2InputCaptureWriteWord(MSH2, NULL, 0, 0);
      KRL_CPU(NULL);
      if (yabsys.IsSSH2Running && s > s1)
         f->exec_sync(SSH2, s - s1);
   } else if (yabsys.IsSSH2Running && s > 0)
      f->exec_sync(SSH2, s);
   if (t0)
      t2 = krl_now();
   KRL_PHASE(KRL_LP_SCU);
   if (s > 0)
      ScuExec(s);
#if KR_MEASURE
   if (UNLIKELY(krl_on)) {
      const uint64_t te = krl_now();
      if (t0) {
         krl_samp = 0;
         krl_acc[KRL_LP_M] += (t1 - t0) * 16;
         krl_acc[KRL_LP_S] += (t2 - t1) * 16;
         krl_acc[KRL_LP_SCU] += (te - t2) * 16;
      }
      krl_acc[KRL_SH2] += te - tq - (krl_acc[KRL_SCSP_WAIT] - w0);
   }
#endif
   KRL_TALLY(KRL_C_QUANTA, 1);
   KRL_PHASE(KRL_EMU_TOTAL);
   if (cause)
      KRL_TALLY(KRL_C_CUT_IC + cause - 1, 1);
   if (UNLIKELY(krp_on))
      krp_qend((uint32_t)s, cause, small, nlog, npieces);
   return s;
}

static void kr_end_deciline(const krsched_frame *f)
{
   KRL_TIME(KRL_SMPC, SmpcExec(f->cycles[yabsys.DecilineCount][1][!yabsys.IsPal]));
   KRL_TIME(KRL_CD, Cs2Exec(f->cycles[yabsys.DecilineCount][1][!yabsys.IsPal]));
   yabsys.DecilineCount = (yabsys.DecilineCount + 1) % f->steps;
   if (yabsys.DecilineCount == 0)
      yabsys.LineCount++;
   if (yabsys.LineCount < yabsys.MaxLineCount)   /* B9b-2: the sound requests due by the next deciline (krsndpos.h) */
      KR_SCSP_POS(yabsys.LineCount * f->steps + yabsys.DecilineCount, yabsys.MaxLineCount * f->steps);
}

void krsched_span(const krsched_frame *f)
{
   const int ntsc = !yabsys.IsPal;
   int left = f->cycles[yabsys.DecilineCount][0][ntsc];   /* cycles to the end of the current deciline */
   int span = left, ndec = 1;
   if (kr_sched == 2) {
      int d = yabsys.DecilineCount, line = yabsys.LineCount;
      for (;;) {
         if (++d == f->steps) {
            d = 0;
            line++;
         }
         if (line >= yabsys.MaxLineCount || kr_dec_event(f, d, line))
            break;
         span += f->cycles[d][0][ntsc];
         ndec++;
      }
   }
   while (span > 0) {
      int q = kr_sched_q, small = 0, s;
      if (kr_sched == 2 && q > f->min_step) {
         if (kr_dma_ev) {   /* the quantum ends where the DMA does (at least 32) */
            const int l = kr_dma_left();
            if (l && l < q) {
               q = l > f->min_step ? l : f->min_step;
               small = 1;
               KRL_TALLY(KRL_C_Q32_DMA, 1);
            }
         } else if (ScuRegs->dma0.TransferNumber > 0 || ScuRegs->dma1.TransferNumber > 0 ||
             ScuRegs->dma2.TransferNumber > 0) {
            q = f->min_step;
            small = 1;
            KRL_TALLY(KRL_C_Q32_DMA, 1);
         }
         if (small) {
         } else if (kr_hot_left > 0) {
            q = f->min_step;
            small = 2;
            KRL_TALLY(KRL_C_Q32_HOT, 1);
         }
      }
      if (q > span)
         q = span;
      if (kr_sched == 1 && q > left)
         q = left;
      s = kr_quantum(f, q, small);
      if (kr_hot_left > 0)
         kr_hot_left -= s;
      span -= s;
      left -= s;
      while (left <= 0 && ndec > 0) {
         kr_end_deciline(f);
         if (--ndec > 0)
            left += f->cycles[yabsys.DecilineCount][0][ntsc];
      }
   }
}
