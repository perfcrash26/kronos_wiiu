/*  Wii U port of Kronos: F4L, the closed form of poll loops, in the SH-2 to PowerPC recompiler (krppc.c).
    Owns the F4L switch and counters (krppc_poll_loops, krppc_poll_closed, krppc_poll_limited, krppc_poll_sum:
    krppc.h) and the per-CPU turn snapshot (krppc_poll_snap). Entry points (krppc_int.h): poll_loop (the scan, when
    a block is compiled), emit_poll_entry (at the block's start), emit_poll_closed (at its back branch, from
    emit_branch).

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

#include "krppc_int.h"

//////////////////////////////////////////////////////////////////////////////
// F4L: the closed form of poll loops (tests F4La-F4Lf, F5r in wiiu/tests/krppc)
//
// A poll loop is a block that branches back to its own start on T (bt, bf, bt/s, bf/s), whose turn reads one word
// and stores nothing: every register it writes is written before the turn reads it (its old value never matters),
// but counters (only add #imm on themselves), and T is set before the branch reads it. Its read's address comes from
// registers the turn does not write. Within a slice nothing else writes Work RAM (the other CPU and DMA run between
// slices, the span scheduler redoes its store log between pieces), so once a turn starts in the state it ends in
// (both open rows, the bus flag) every next turn repeats it: the same value read, the same registers, the counters
// + delta, the same cycles C. At the back branch the turns left before the budget (cycles + k * C < budget: the
// loop tests rise, the last one decides) are added at once; the block then runs on as always (the turn the slice
// ends in runs normally). The read must be Work RAM (High or Low, any mirror, aligned) or FTCSR (byte): its read
// moves the timer (FRTExec, linear between events), so k stops before the first read that would see a compare
// match or the overflow (krppc_frt_turns). Anything else (devices: reads with effects, values that move with time)
// takes no closed form.

int krppc_poll_loops = 1;   /* krppc.h */
u32 krppc_poll_closed, krppc_poll_limited, krppc_poll_sum[2];
u32 krppc_poll_snap[2][8];   /* krppc_int.h */

/* uses (bit r), definition (16 + r, 32 T), load (1 = @Rm, 2 = @(R0,Rm), 3 = @(disp,GBR), 4 = @(disp,Rm); size) of a
   word the poll scan allows; 0 when it is not allowed */
typedef struct { u32 use, def; int tdef, load, size, m, disp, add; } poll_word;

static const int lsz[3] = { 1, 2, 4 };

/* poll_decode by the word's top nibble (o cleared, add = -1): 0x0 nop, clrt, sett, mov.x @(R0,Rm),Rn */
static int poll_decode_0(u16 w, int n, int m, int lo4, poll_word *o)
{
   if (w == 0x0009)
      return 1;
   if (w == 0x0008 || w == 0x0018)                    /* clrt sett */
      return o->tdef = 1;
   if (lo4 >= 0xC && lo4 <= 0xE)                       /* mov.x @(R0,Rm),Rn */
   {
      o->use = 1u | 1u << m;
      o->def = 1u << n;
      o->load = 2;
      o->size = lsz[lo4 - 0xC];
      o->m = m;
      return 1;
   }
   return 0;
}

/* 0x2, 0x3: two-register tests, compares and arithmetic */
static int poll_decode_23(u16 w, int n, int m, int lo4, poll_word *o)
{
   if ((w >> 12) == 0x2)
   {
      if (lo4 == 0x8 || lo4 == 0xC)                       /* tst cmp/str */
      {
         o->use = 1u << m | 1u << n;
         return o->tdef = 1;
      }
      if (lo4 >= 0x9 && lo4 <= 0xB)                       /* and xor or */
      {
         o->use = 1u << m | 1u << n;
         o->def = 1u << n;
         return 1;
      }
      return 0;
   }
   if (lo4 == 0x0 || lo4 == 0x2 || lo4 == 0x3 || lo4 == 0x6 || lo4 == 0x7)   /* cmp/eq hs ge hi gt */
   {
      o->use = 1u << m | 1u << n;
      return o->tdef = 1;
   }
   if (lo4 == 0x8 || lo4 == 0xC)                       /* sub add */
   {
      o->use = 1u << m | 1u << n;
      o->def = 1u << n;
      return 1;
   }
   return 0;
}

/* 0x4: cmp/pz, cmp/pl, shifts */
static int poll_decode_4(int n, int lo8, poll_word *o)
{
   if (lo8 == 0x11 || lo8 == 0x15)                     /* cmp/pz cmp/pl */
   {
      o->use = 1u << n;
      return o->tdef = 1;
   }
   if (lo8 == 0x00 || lo8 == 0x01 || lo8 == 0x20 || lo8 == 0x21)   /* shll shlr shal shar: T too */
      o->tdef = 1;
   else if (!(lo8 == 0x08 || lo8 == 0x09 || lo8 == 0x18 || lo8 == 0x19 || lo8 == 0x28 || lo8 == 0x29))
      return 0;
   o->use = 1u << n;
   o->def = 1u << n;
   return 1;
}

/* 0x6: mov.x @Rm,Rn and the register moves */
static int poll_decode_6(int n, int m, int lo4, poll_word *o)
{
   if (lo4 <= 0x2)                                     /* mov.x @Rm,Rn */
   {
      o->use = 1u << m;
      o->def = 1u << n;
      o->load = 1;
      o->size = lsz[lo4];
      o->m = m;
      return 1;
   }
   if (lo4 == 0x3 || lo4 >= 0x7)                       /* mov, not, swap, neg, ext (negc: T) */
   {
      if (lo4 == 0xA)                                  /* negc: T */
         return 0;
      o->use = 1u << m;
      o->def = 1u << n;
      return 1;
   }
   return 0;
}

/* 0x8, 0xC: the R0 forms */
static int poll_decode_8c(u16 w, int n, int m, int lo4, int lo8, poll_word *o)
{
   if ((w >> 12) == 0x8)
   {
      if (n == 0x4 || n == 0x5)                           /* mov.b/w @(disp,Rm),R0 */
      {
         o->use = 1u << m;
         o->def = 1u;
         o->load = 4;
         o->size = n == 4 ? 1 : 2;
         o->m = m;
         o->disp = lo4 * o->size;
         return 1;
      }
      if (n == 0x8)                                       /* cmp/eq #imm,R0 */
      {
         o->use = 1u;
         return o->tdef = 1;
      }
      return 0;
   }
   if (n >= 0x4 && n <= 0x6)                           /* mov.x @(disp,GBR),R0 */
   {
      o->def = 1u;
      o->load = 3;
      o->size = lsz[n - 4];
      o->disp = lo8 * o->size;
      return 1;
   }
   if (n == 0x8)                                       /* tst #imm,R0 */
   {
      o->use = 1u;
      return o->tdef = 1;
   }
   if (n >= 0x9 && n <= 0xB)                           /* and xor or #imm,R0 */
   {
      o->use = 1u;
      o->def = 1u;
      return 1;
   }
   return 0;
}

static int poll_decode(u16 w, poll_word *o)
{
   const int n = (w >> 8) & 15, m = (w >> 4) & 15, lo4 = w & 15, lo8 = w & 0xFF;
   memset(o, 0, sizeof(*o));
   o->add = -1;
   switch (w >> 12)
   {
   case 0x0:
      return poll_decode_0(w, n, m, lo4, o);
   case 0x2:
   case 0x3:
      return poll_decode_23(w, n, m, lo4, o);
   case 0x4:
      return poll_decode_4(n, lo8, o);
   case 0x5:                                              /* mov.l @(disp,Rm),Rn */
      o->use = 1u << m;
      o->def = 1u << n;
      o->load = 4;
      o->size = 4;
      o->m = m;
      o->disp = lo4 * 4;
      return 1;
   case 0x6:
      return poll_decode_6(n, m, lo4, o);
   case 0x7:                                              /* add #imm,Rn */
      o->use = 1u << n;
      o->def = 1u << n;
      o->add = (s8)lo8;
      o->m = n;
      return 1;
   case 0x8:
   case 0xC:
      return poll_decode_8c(w, n, m, lo4, lo8, o);
   case 0xE:                                              /* mov #imm,Rn */
      o->def = 1u << n;
      return 1;
   }
   return 0;
}

/* b is a poll loop: 1 and *p (its read, counters), else 0 */
int poll_loop(const krblk *b, krppc_poll *p)
{
   const int n = b->n;
   const u16 last = n ? b->insn[n - 1] : 0;
   const int ds = (last & 0xFD00) == 0x8D00;   /* bt/s bf/s */
   poll_word w[KRBLK_MAX_INSNS + 1];
   u32 wr = 0, other = 0, done = 0;
   int nw = 0, i, r, loads = 0, tset = 0;

   if (n < 2 || n > 12 || (last & 0xF900) != 0x8900 ||
       b->pc + 2 * (u32)(n - 1) + 4 + (u32)((s32)(s8)(last & 0xFF) * 2) != b->pc)
      return 0;
   for (i = 0; i < n - 1; i++)
      if (!poll_decode(b->insn[i], &w[nw++]))
         return 0;
   if (ds && !poll_decode(b->dslot, &w[nw++]))
      return 0;
   memset(p, 0, sizeof(*p));
   /* the counters: registers only add #imm touches */
   for (i = 0; i < nw; i++)
   {
      wr |= w[i].def;
      if (w[i].add < 0)
         other |= w[i].use | w[i].def;
   }
   for (i = 0; i < nw; i++)
      if (w[i].add >= 0 && !(other & 1u << w[i].m))
      {
         p->cnt |= (u16)(1u << w[i].m);
         p->delta[w[i].m] += w[i].add;
      }
   for (i = 0; i < nw; i++)
   {
      const int slot = ds && i == nw - 1;
      if (w[i].add >= 0 && (p->cnt & 1u << w[i].m))
         continue;
      if (w[i].use & wr & ~done)
         return 0;   /* the value of the turn before */
      if (w[i].load)
      {
         if (loads++ || (w[i].use & wr))
            return 0;
         p->form = w[i].load;
         p->size = w[i].size;
         p->m = w[i].m;
         p->disp = w[i].disp;
      }
      if (w[i].tdef && !slot)
         tset = 1;
      done |= w[i].def;
   }
   if (!loads || !tset)
      return 0;
   for (r = 0; r < 16; r++)
      if ((p->cnt & 1u << r) && p->delta[r] == 0)
         p->cnt &= (u16)~(1u << r);
   p->ds = ds;
   return 1;
}

/* FTCSR: the turns of k (the budget's, snap[5]; C in snap[4]) whose reads see no new flag. The turn just done read
   FTCSR (FRTExec at that read: frtcycles, FRC, leftover); the j-th next read comes j * C later and sees an event
   when FRC + (j * C + leftover) >> shift reaches OCRA (flag A clear), OCRB (flag B clear) or 0x10000 (always:
   the overflow wraps FRC). FRTExec's step composes (one read after k * C leaves FRC and leftover as k reads), so
   the k skipped reads change nothing but FTCSRM, which this turn's read already cleared. */
static u32 FASTCALL krppc_frt_turns(SH2_struct *sh, u32 cpu)
{
   const u32 c = krppc_poll_snap[cpu & 1][4], kb = krppc_poll_snap[cpu & 1][5];
   const u32 frc = sh->onchip.FRC.all, s = sh->frc.shift;
   u32 lim = 0x10000, room, kf;

   /* an OCRA match that cleared FRC left leftover += (0 - OCRA) << shift (FRTExec): the next step may wrap 2^32,
      so steps do not compose until a read brings leftover below 1 << shift again */
   if (sh->frc.leftover >> s)
      return 0;
   if (frc < sh->onchip.OCRA && !(sh->onchip.FTCSR & 0x08))
      lim = sh->onchip.OCRA;
   if (frc < sh->onchip.OCRB && !(sh->onchip.FTCSR & 0x04) && sh->onchip.OCRB < lim)
      lim = sh->onchip.OCRB;
   room = ((lim - frc) << s) - sh->frc.leftover;   /* > 0: frc < lim, leftover < 1 << shift */
   kf = c ? (room - 1) / c : 0;
   if (kf >= kb)
      return kb;
   krppc_poll_limited++;
   return kf;
}

/* at the poll block's start: the snapshot its back branch compares with */
void emit_poll_entry(const krblk *b)
{
   const u32 lw = A(&lastLWRamBankCol);
   const int f = rget(XF), t = rget(X8);

   TAG(BODY);
   lis_addr(f, A(krppc_poll_snap[b->cpu]));
   ppc_stw(RCYC, f, 0);
   ppc_lwz(t, RROW, 0);
   ppc_stw(t, f, 4);
   ppc_lis(t, HA16(lw));
   ppc_lwz(t, t, LO16(lw));
   ppc_stw(t, f, 8);
   ppc_lbz(t, RCTX, OFF_ABUS);
   ppc_stw(t, f, 12);
   rput2(f, t);
}

/* the closed form's first test: the turn started as it ends (both open rows, the bus flag); leaves f (the snapshot)
   and t taken */
static void poll_same_state(u32 snap, int *skip, int *ns, int *fp, int *tp)
{
   const u32 lw = A(&lastLWRamBankCol);
   int f, t, u;

   f = rget(XF);
   t = rget(X8);
   u = rget(X9);
   lis_addr(f, snap);
   ppc_lwz(t, f, 4);
   ppc_lwz(u, RROW, 0);
   ppc_cmplw(t, u);
   skip[(*ns)++] = bc_fwd(BO_FALSE, BI_CR0_EQ);
   ppc_lwz(t, f, 8);
   ppc_lis(u, HA16(lw));
   ppc_lwz(u, u, LO16(lw));
   ppc_cmplw(t, u);
   skip[(*ns)++] = bc_fwd(BO_FALSE, BI_CR0_EQ);
   ppc_lwz(t, f, 12);
   ppc_lbz(u, RCTX, OFF_ABUS);
   ppc_cmplw(t, u);
   skip[(*ns)++] = bc_fwd(BO_FALSE, BI_CR0_EQ);
   rput(u);
   *fp = f;
   *tp = t;
}

/* the read's address (from registers the turn does not write) in a; ram[0] / ram[1] taken when it is High / Low
   Work RAM (any mirror, aligned) */
static int poll_read_addr(const krppc_poll *p, int *ram)
{
   const u32 align = p->size == 4 ? 3 : (u32)p->size - 1;
   int a, u, z;

   a = p->form == 3 ? get_x(XA, OFF_GBR) : get_r(XA, p->m);
   if (p->form == 2)
   {
      u = get_r(X9, 0);
      ppc_add(a, a, u);
      rput(u);
   }
   else if (p->disp)
      ppc_addi(a, a, p->disp);
   z = rget(X0);
   if (p->size == 1)
   {
      ppc_xoris(z, a, 0x0600);
      ppc_andis(z, z, 0xCE00);             /* High Work RAM, any mirror */
      ram[0] = bc_fwd(BO_TRUE, BI_CR0_EQ);
      ppc_xoris(z, a, 0x0020);
      ppc_andis(z, z, 0xCFF0);             /* Low */
      ram[1] = bc_fwd(BO_TRUE, BI_CR0_EQ);
   }
   else
   {
      ppc_rotlwi(z, a, 8);
      ppc_xori(z, z, 0x06);
      ppc_andi(z, z, 0xCE | (align << 8));
      ram[0] = bc_fwd(BO_TRUE, BI_CR0_EQ);
      ppc_rotlwi(z, a, 12);
      ppc_xori(z, z, 0x002);
      ppc_andi(z, z, 0xCFF | (align << 12));
      ram[1] = bc_fwd(BO_TRUE, BI_CR0_EQ);
   }
   rput(z);
   return a;
}

/* not Work RAM, a byte: FTCSR, k from C, the budget's turns and the timer (krppc_frt_turns) in XV; else no closed
   form. Gives f, t and a back; the jump to the join (-1: none) */
static int poll_ftcsr_k(const krblk *b, const krppc_poll *p, int f, int t, int a, int *skip, int *ns)
{
   int c, join = -1;

   if (p->size == 1)
   {
      li32(t, 0xFFFFFE11u);
      ppc_cmplw(a, t);
      skip[(*ns)++] = bc_fwd(BO_FALSE, BI_CR0_EQ);
      c = rget(XC);
      ppc_lwz(t, f, 0);
      ppc_subf(c, t, RCYC);
      ppc_stw(c, f, 16);
      ppc_subf(t, RCYC, RBUD);
      ppc_addi(t, t, -1);
      ppc_divwu(t, t, c);
      ppc_stw(t, f, 20);
      ppc_li(a, b->cpu);
      rput3(f, t, c);
      TAG(CALL);
      call_fn((void *)krppc_frt_turns, KRPPC_SIG_RD32);
      J.abus_known = 0;
      TAG(BODY);
      rget(XV);
      join = b_fwd();
      rput(XV);
   }
   else
   {
      skip[(*ns)++] = b_fwd();   /* anything else: no closed form */
      rput(a);
      rput2(f, t);
   }
   return join;
}

/* k (XV, not 0) turns at once: the cycles k * C, the counters, the statistics; f, t, c, k given back */
static void poll_add_turns(const krppc_poll *p, int f, int t, int c, int k)
{
   int i;

   ppc_mullw(t, k, c);
   ppc_add(RCYC, RCYC, t);
   lis_addr(f, A(krppc_poll_sum));   /* the turns and cycles skipped */
   ppc_lwz(c, f, 0);
   ppc_add(c, c, k);
   ppc_stw(c, f, 0);
   ppc_lwz(c, f, 4);
   ppc_add(c, c, t);
   ppc_stw(c, f, 4);
   for (i = 0; i < 16; i++)
      if (p->cnt & 1u << i)
      {
         const int v = get_r(X11, i);
         li32(t, (u32)(s32)p->delta[i]);
         ppc_mullw(t, k, t);
         ppc_add(v, v, t);
         put_r(v, i);
      }
   lis_addr(f, A(&krppc_poll_closed));
   ppc_lwz(t, f, 0);
   ppc_addi(t, t, 1);
   ppc_stw(t, f, 0);
   rput3(f, t, c);
   rput(k);
}

/* at the back branch of a poll loop, the turn done (RCYC: after it): the closed form (see poll_loop) */
void emit_poll_closed(const krblk *b, const krppc_poll *p)
{
   const u32 snap = A(krppc_poll_snap[b->cpu]);
   int skip[8], ns = 0, i, f, t, a, c, k, ram[2], join;

   TAG(BODY);
   ppc_cmplw(RCYC, RBUD);
   skip[ns++] = bc_fwd(BO_FALSE, BI_CR0_LT);
   poll_same_state(snap, skip, &ns, &f, &t);
   a = poll_read_addr(p, ram);
   join = poll_ftcsr_k(b, p, f, t, a, skip, &ns);
   // Work RAM: k = (budget - cycles - 1) / C
   patch(ram[0], J.P);
   patch(ram[1], J.P);
   f = rget(XF);
   t = rget(X8);
   c = rget(XC);
   k = rget(XV);
   lis_addr(f, snap);
   ppc_lwz(t, f, 0);
   ppc_subf(c, t, RCYC);
   ppc_subf(k, RCYC, RBUD);
   ppc_addi(k, k, -1);
   ppc_divwu(k, k, c);
   if (join >= 0)
      patch(join, J.P);
   // both: C again (a call lost it), then k turns at once
   lis_addr(f, snap);
   ppc_lwz(t, f, 0);
   ppc_subf(c, t, RCYC);
   ppc_cmpwi(k, 0);
   skip[ns++] = bc_fwd(BO_TRUE, BI_CR0_EQ);
   poll_add_turns(p, f, t, c, k);
   for (i = 0; i < ns; i++)
      patch(skip[i], J.P);
   mirror_reset();   /* the paths join */
}
