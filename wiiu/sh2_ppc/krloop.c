/*  Wii U port of Kronos: busy-wait loop analysis for the SH-2 block cache. The interface is in krloop.h.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/

#include <string.h>
#include "sh2core.h"
#include "memory.h"
#include "krblk.h"
#include "krloop.h"

/* an SH-2 word that writes memory or leaves the loop's control (calls, traps, returns, SR loads) */
static int word_not_idle(u16 w)
{
   const int hi = w >> 12, lo4 = w & 0xF, lo8 = w & 0xFF;
   if (hi == 0x2 && (lo4 <= 0x2 || (lo4 >= 0x4 && lo4 <= 0x6)))
      return 1;                                    /* mov.x Rm,@Rn / @-Rn */
   if (hi == 0x0 && lo4 >= 0x4 && lo4 <= 0x6)
      return 1;                                    /* mov.x Rm,@(R0,Rn) */
   if (hi == 0x1)
      return 1;                                    /* mov.l Rm,@(disp,Rn) */
   if ((w & 0xFE00) == 0x8000)
      return 1;                                    /* mov.b/w R0,@(disp,Rn) */
   if (hi == 0xC && ((w >> 8 & 0xF) <= 0x3 || (w >> 8 & 0xF) >= 0xC))
      return 1;                                    /* mov.x R0,@(disp,GBR), trapa, xx.b #imm,@(R0,GBR) */
   if (hi == 0x4 && (lo4 == 0x2 || lo4 == 0x3 || lo8 == 0x1B || lo4 == 0xB || lo4 == 0x7 || lo4 == 0xE))
      return 1;                                    /* sts.l/stc.l @-Rn, tas.b, jsr/jmp, ldc.l/ldc (SR...) */
   if (hi == 0xB || w == 0x000B || w == 0x002B || (hi == 0x0 && (lo8 == 0x03 || lo8 == 0x23)))
      return 1;                                    /* bsr, rts, rte, bsrf, braf */
   return 0;
}

/* a short block that branches back to its own start and stores nothing: a busy-wait loop (its outcome cannot
   change inside one slice) */
int krloop_is_idle(const krblk *b)
{
   u16 last;
   u32 at, target;
   int i;
   if (b->n == 0 || b->n > 8)
      return 0;
   for (i = 0; i < b->n - 1; i++)
      if (word_not_idle(b->insn[i]))
         return 0;
   if (b->dslot && word_not_idle(b->dslot))
      return 0;
   last = b->insn[b->n - 1];
   at = b->pc + 2 * (b->n - 1);
   if ((last & 0xF900) == 0x8900)                  /* bt bf bt/s bf/s */
      target = at + 4 + (u32)((s32)(s8)(last & 0xFF) * 2);
   else if ((last & 0xF000) == 0xA000)             /* bra */
      target = at + 4 + (u32)((((s32)(last & 0xFFF) << 20) >> 20) * 2);
   else
      return 0;
   return target == b->pc;
}

/* the event counters (krprobe.h) and the profiler: 2 a busy-wait loop as krloop_is_idle sees one, 3 another block
   that branches back to its own start (stores, calls or longer), 1 anything else; cached in b->loopcls */
int krloop_class(const krblk *b)
{
   u16 last;
   u32 at, target;
   if (krloop_is_idle(b))
      return 2;
   if (b->n == 0)
      return 1;
   last = b->insn[b->n - 1];
   at = b->pc + 2 * (b->n - 1);
   if ((last & 0xF900) == 0x8900)
      target = at + 4 + (u32)((s32)(s8)(last & 0xFF) * 2);
   else if ((last & 0xF000) == 0xA000)
      target = at + 4 + (u32)((((s32)(last & 0xFFF) << 20) >> 20) * 2);
   else
      return 1;
   return target == b->pc ? 3 : 1;
}

typedef struct
{
   krloop_info *fi;
   krloop_sym s[16];
   u16 other;          /* registers used by anything but add #imm,Rn / dt Rn on themselves */
   u16 addw, dtw;
   s32 add[16];
} scan_state;

static void scan_use(scan_state *a, int r)
{
   a->other |= (u16)(1u << r);
}

static void scan_set(scan_state *a, int r, int k, u32 v)
{
   scan_use(a, r);
   a->s[r].k = (u8)k;
   a->s[r].r = (u8)r;
   a->s[r].sz = 0;
   a->s[r].a = v;
   a->s[r].off = 0;
}

static int scan_load(scan_state *a, int sz, const krloop_sym *x, const krloop_sym *y, s32 disp)
{
   krloop_load *l;
   if (a->fi->nload >= KRLOOP_LOADS || x->k == LS_UNK || (y && y->k == LS_UNK))
      return 0;
   l = &a->fi->load[a->fi->nload++];
   l->sz = (u8)sz;
   l->nop = y ? 2 : 1;
   l->op[0] = *x;
   l->op[0].off += disp;
   if (y)
      l->op[1] = *y;
   return 1;
}

static int scan_lit(scan_state *a, int r, int sz, u32 addr)
{
   krloop_sym c;
   c.k = LS_CONST; c.r = 0; c.sz = 0; c.a = addr; c.off = 0;
   if (!scan_load(a, sz, &c, NULL, 0))
      return 0;
   scan_set(a, r, LS_LIT, addr);
   a->s[r].sz = (u8)sz;
   return 1;
}

static const int lsz[3] = { 1, 2, 4 };

/* scan_insn by the word's top nibble: 0x0 nop, clrt, sett, movt, mov.x @(R0,Rm),Rn */
static int scan_insn_0(scan_state *a, u16 w, int n, int m, int lo4, int lo8)
{
   if (w == 0x0009 || w == 0x0008 || w == 0x0018)   /* nop clrt sett */
      return 1;
   if (lo8 == 0x29)                                  /* movt */
   {
      scan_set(a, n, LS_UNK, 0);
      return 1;
   }
   if (lo4 >= 0xC && lo4 <= 0xE)                     /* mov.x @(R0,Rm),Rn */
   {
      if (!scan_load(a, lsz[lo4 - 0xC], &a->s[0], &a->s[m], 0))
         return 0;
      scan_use(a, 0);
      scan_use(a, m);
      scan_set(a, n, LS_UNK, 0);
      return 1;
   }
   return 0;
}

/* 0x2, 0x3: two-register tests, compares and arithmetic */
static int scan_insn_23(scan_state *a, u16 w, int n, int m, int lo4)
{
   if ((w >> 12) == 0x2)
   {
      if (lo4 == 0x8 || lo4 == 0xC)                     /* tst cmp/str */
      {
         scan_use(a, n);
         scan_use(a, m);
         return 1;
      }
      if (lo4 >= 0x9 && lo4 <= 0xB)                     /* and xor or */
      {
         scan_use(a, m);
         scan_set(a, n, LS_UNK, 0);
         return 1;
      }
      return 0;
   }
   if (lo4 == 0x0 || lo4 == 0x2 || lo4 == 0x3 || lo4 == 0x6 || lo4 == 0x7)   /* cmp/eq hs ge hi gt */
   {
      scan_use(a, n);
      scan_use(a, m);
      return 1;
   }
   if (lo4 == 0x8 || lo4 == 0xC)                     /* sub add */
   {
      scan_use(a, m);
      scan_set(a, n, LS_UNK, 0);
      return 1;
   }
   return 0;
}

/* 0x4: dt, cmp/pz, cmp/pl, shifts */
static int scan_insn_4(scan_state *a, int n, int lo8)
{
   if (lo8 == 0x10)                                  /* dt */
   {
      if (a->dtw)
         return 0;
      a->dtw = (u16)(1u << n);
      a->s[n].k = LS_UNK;
      return 1;
   }
   if (lo8 == 0x11 || lo8 == 0x15)                   /* cmp/pz cmp/pl */
   {
      scan_use(a, n);
      return 1;
   }
   if (lo8 == 0x00 || lo8 == 0x01 || lo8 == 0x20 || lo8 == 0x21 || lo8 == 0x08 || lo8 == 0x09 ||
       lo8 == 0x18 || lo8 == 0x19 || lo8 == 0x28 || lo8 == 0x29)   /* shifts */
   {
      scan_set(a, n, LS_UNK, 0);
      return 1;
   }
   return 0;
}

/* 0x6: mov.x @Rm,Rn and the register moves */
static int scan_insn_6(scan_state *a, int n, int m, int lo4)
{
   krloop_sym g;

   if (lo4 <= 0x2)                                   /* mov.x @Rm,Rn */
   {
      if (!scan_load(a, lsz[lo4], &a->s[m], NULL, 0))
         return 0;
      scan_use(a, m);
      scan_set(a, n, LS_UNK, 0);
      return 1;
   }
   if (lo4 == 0x3)                                   /* mov Rm,Rn */
   {
      g = a->s[m];
      scan_use(a, m);
      scan_set(a, n, LS_UNK, 0);
      a->s[n] = g;
      return 1;
   }
   if (lo4 >= 0x7 && lo4 != 0xA)                     /* not swap neg ext */
   {
      scan_use(a, m);
      scan_set(a, n, LS_UNK, 0);
      return 1;
   }
   return 0;
}

/* 0x8: mov.b/w @(disp,Rm),R0, cmp/eq #imm,R0 */
static int scan_insn_8(scan_state *a, int n, int m, int lo4)
{
   if (n == 0x4 || n == 0x5)                         /* mov.b/w @(disp,Rm),R0 */
   {
      if (!scan_load(a, n == 4 ? 1 : 2, &a->s[m], NULL, lo4 * (n == 4 ? 1 : 2)))
         return 0;
      scan_use(a, m);
      scan_set(a, 0, LS_UNK, 0);
      return 1;
   }
   if (n == 0x8)                                     /* cmp/eq #imm,R0 */
   {
      scan_use(a, 0);
      return 1;
   }
   return 0;
}

/* 0xC: the GBR loads, mova and the #imm,R0 forms */
static int scan_insn_c(scan_state *a, u32 pc, int dslot, int n, int lo8)
{
   krloop_sym g;

   if (n >= 0x4 && n <= 0x6)                         /* mov.x @(disp,GBR),R0 */
   {
      g.k = LS_GBR; g.r = 0; g.sz = 0; g.a = 0; g.off = 0;
      if (!scan_load(a, lsz[n - 4], &g, NULL, lo8 * lsz[n - 4]))
         return 0;
      scan_set(a, 0, LS_UNK, 0);
      return 1;
   }
   if (n == 0x7)                                     /* mova */
   {
      if (dslot)
         return 0;
      scan_set(a, 0, LS_CONST, ((pc + 4) & 0xFFFFFFFC) + lo8 * 4);
      return 1;
   }
   if (n == 0x8)                                     /* tst #imm,R0 */
   {
      scan_use(a, 0);
      return 1;
   }
   if (n >= 0x9 && n <= 0xB)                         /* and xor or #imm,R0 */
   {
      scan_set(a, 0, LS_UNK, 0);
      return 1;
   }
   return 0;
}

/* one instruction of the loop body or its delay slot (pc: its address); 0 when it is not allowed */
static int scan_insn(scan_state *a, u16 w, u32 pc, int dslot)
{
   const int n = (w >> 8) & 0xF, m = (w >> 4) & 0xF, lo4 = w & 0xF, lo8 = w & 0xFF;
   switch (w >> 12)
   {
   case 0x0:
      return scan_insn_0(a, w, n, m, lo4, lo8);
   case 0x2:
   case 0x3:
      return scan_insn_23(a, w, n, m, lo4);
   case 0x4:
      return scan_insn_4(a, n, lo8);
   case 0x5:                                            /* mov.l @(disp,Rm),Rn */
      if (!scan_load(a, 4, &a->s[m], NULL, lo4 * 4))
         return 0;
      scan_use(a, m);
      scan_set(a, n, LS_UNK, 0);
      return 1;
   case 0x6:
      return scan_insn_6(a, n, m, lo4);
   case 0x7:                                            /* add #imm,Rn */
      a->addw |= (u16)(1u << n);
      a->add[n] += (s8)lo8;
      if (a->s[n].k != LS_UNK)
         a->s[n].off += (s8)lo8;
      return 1;
   case 0x8:
      return scan_insn_8(a, n, m, lo4);
   case 0x9:                                            /* mov.w @(disp,PC),Rn */
      return !dslot && scan_lit(a, n, 2, pc + 4 + lo8 * 2);
   case 0xC:
      return scan_insn_c(a, pc, dslot, n, lo8);
   case 0xD:                                            /* mov.l @(disp,PC),Rn */
      return !dslot && scan_lit(a, n, 4, ((pc + 4) & 0xFFFFFFFC) + lo8 * 4);
   case 0xE:                                            /* mov #imm,Rn */
      scan_set(a, n, LS_CONST, (u32)(s32)(s8)lo8);
      return 1;
   }
   return 0;
}

/* the self-loop b as a sum of polled loads: 1 when every instruction is one the scan follows (loads from Work RAM,
   the BIOS or its literals at addresses from registers, constants or GBR; counting adds and dt) */
int krloop_scan(const krblk *b, krloop_info *out)
{
   krloop_info fi;
   scan_state a;
   const int n = b->n;
   u16 last, cnt;
   u32 at, target;
   int i, delay;

   if (n < 1 || n > 8)
      return 0;
   last = b->insn[n - 1];
   at = b->pc + 2 * (n - 1);
   if ((last & 0xF900) == 0x8900)                  /* bt bf bt/s bf/s */
      target = at + 4 + (u32)((s32)(s8)(last & 0xFF) * 2);
   else if ((last & 0xF000) == 0xA000 && last != 0xAFFE)   /* bra (bra . is SH2InfiniteLoop) */
      target = at + 4 + (u32)((((s32)(last & 0xFFF) << 20) >> 20) * 2);
   else
      return 0;
   if (target != b->pc)
      return 0;
   delay = (krblk_flags[last] & KRBLK_DELAY) != 0;
   memset(&fi, 0, sizeof(fi));
   memset(&a, 0, sizeof(a));
   fi.dt = 16;
   a.fi = &fi;
   for (i = 0; i < 16; i++)
   {
      a.s[i].k = LS_REG;
      a.s[i].r = (u8)i;
   }
   if (delay && b->end != b->idx + n + 1)
      goto no;
   for (i = 0; i < n - 1; i++)
      if (!scan_insn(&a, b->insn[i], b->pc + 2 * i, 0))
         goto no;
   if (delay && !scan_insn(&a, b->dslot, at + 2, 1))
      goto no;
   cnt = (u16)((a.addw | a.dtw) & ~a.other);
   if (a.dtw & a.addw)
      cnt &= (u16)~a.dtw;   /* dt on a register that is also added to: not counted (the steady test decides) */
   fi.cnt = cnt;
   for (i = 0; i < 16; i++)
   {
      if (cnt & (1u << i))
      {
         fi.delta[i] = a.add[i] - ((a.dtw >> i) & 1);
         if (a.dtw & (1u << i))
            fi.dt = (u8)i;
      }
      else if (a.s[i].k == LS_REG && a.s[i].r == i && a.s[i].off != 0)
         goto no;   /* stepped every pass and used: never steady (a counting loop doing work) */
   }
   *out = fi;
   return 1;
no:
   *out = fi;
   return 0;
}

u32 krloop_value(const SH2_struct *sh, const krloop_sym *s)
{
   u32 v, x;
   switch (s->k)
   {
   case LS_REG: v = sh->regs.R[s->r]; break;
   case LS_CONST: v = s->a; break;
   case LS_GBR: v = sh->regs.GBR; break;
   default:   /* LS_LIT, in Work RAM or the BIOS (a literal of the block's own code) */
      x = s->a;
      if (((x >> 16) & 0xFFF) <= 0x00F)
         v = s->sz == 2 ? (u32)(s32)(s16)T2ReadWord(BiosRom, x & 0x7FFFF) : T2ReadLong(BiosRom, x & 0x7FFFF);
      else if (((x >> 16) & 0xFFF) <= 0x02F)
         v = s->sz == 2 ? (u32)(s32)(s16)T2ReadWord(LowWram, x & 0xFFFFF) : T2ReadLong(LowWram, x & 0xFFFFF);
      else
         v = s->sz == 2 ? (u32)(s32)(s16)T2ReadWord(HighWram, x & 0xFFFFF) : T2ReadLong(HighWram, x & 0xFFFFF);
      break;
   }
   return v + (u32)s->off;
}
