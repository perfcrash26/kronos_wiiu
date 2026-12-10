/*  Wii U port of Kronos: the self-test of the recompiler's mac.l / mac.w code (krppc.c, bench jitselftest=1). It
    runs one-instruction blocks as generated code and by their handlers from the same random states and compares
    the contexts and the open rows.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

#include "krppc_int.h"

//////////////////////////////////////////////////////////////////////////////
// Self-test of the mac.l / mac.w code (bench jitselftest=1, after the first frame). One-instruction blocks run as
// generated code and by their handlers from the same random state (MACH:MACL near the saturation edges, S random,
// operands with the extremes, High and Low Work RAM, the open row the same or not, the bus flag set or not); the
// whole contexts and the open rows must agree. Work RAM at offset 0xF0000 (256 bytes each), the open rows and the
// last pool slot are scratch and put back; the pool and the code area are flushed before and after.

void krblk_flush_all(void);

static u32 st_rnd(u32 *s)
{
   *s ^= *s << 13;
   *s ^= *s >> 17;
   *s ^= *s << 5;
   return *s;
}

static u32 base_of(int low)   /* the test area: High or Low Work RAM, offset 0xF0000 */
{
   return low ? 0x002F0000u : 0x060F0000u;
}

static u32 st_val(u32 *s)
{
   static const u32 edge[10] = { 0, 1, 0xFFFFFFFFu, 0x7FFFFFFFu, 0x80000000u, 0x00008000u, 0xFFFF8000u,
                                 0x00007FFFu, 0x0000FFFFu, 0x7FFF0000u };
   return (st_rnd(s) & 3) == 0 ? edge[st_rnd(s) % 10] : st_rnd(s);
}

int krppc_selftest(char *msg, unsigned size)
{
   static SH2_struct a, b, seed;
   static u8 save[2][256];
   static const u16 ops[4] = { 0x012F, 0x033F, 0x412F, 0x433F };   /* mac.l @R2+,@R1+ / @R3+,@R3+, mac.w the same */
   static const u32 mach_edge[6] = { 0x00007FFFu, 0x00008000u, 0xFFFF7FFFu, 0xFFFF8000u, 0x00007FFEu, 0xFFFF7FFEu };
   const u32 hw = lastHWRamBankCol, lw = lastLWRamBankCol;
   u32 s = 0x2545F491u, t, bytes, ntr = 0, ns1 = 0, nsat = 0, nslow = 0;
   int o, i;
   krblk *tb;

   if (!MSH2 || !HighWram || !LowWram || yabsys.usecache || !cc_ready() || !krblk_pool_base(NULL))
   {
      snprintf(msg, size, "skipped: no context, pool or code area, or the cache emulation is on");
      return -1;
   }
   tb = krblk_pool_base(&bytes) + bytes / sizeof(krblk) - 1;
   memcpy(save[0], HighWram + 0xF0000, 256);
   memcpy(save[1], LowWram + 0xF0000, 256);
   memcpy(&seed, MSH2, sizeof(seed));
   krblk_flush_all();
   for (o = 0; o < 4; o++)
   {
      const u16 w = ops[o];
      const int n = (w >> 8) & 15, m = (w >> 4) & 15, lng = (w >> 12) == 0, sz = lng ? 4 : 2;
      memset(tb, 0, sizeof(*tb));
      tb->pc = 0x06004000u;
      tb->idx = (tb->pc >> 1) & 0x7FFFF;
      tb->end = tb->idx + 1;
      tb->n = 1;
      tb->area = KRBLK_AREA_HWRAM;
      tb->insn[0] = w;
      tb->fn[0] = opcodeTable[w];
      if (krppc_compile(&seed, tb) != 1)
      {
         snprintf(msg, size, "FAIL: %04x not compiled", w);
         goto fail;
      }
      for (t = 0; t < 5000; t++)
      {
         const int ram = st_rnd(&s) & 1;
         u8 *const mem = ram ? LowWram : HighWram;
         const u32 an = base_of(ram) + (st_rnd(&s) % 32) * sz, am = base_of(ram) + 128 + (st_rnd(&s) % 32) * sz;
         u32 rh, rl, rha, rla;
         for (i = 0; i < 256; i += 4)
            T2WriteLong(mem, 0xF0000 + i, st_val(&s));
         memcpy(&a, &seed, sizeof(a));
         a.regs.R[n] = an;
         if (m != n)
            a.regs.R[m] = am;
         a.regs.MACH = (st_rnd(&s) & 1) ? mach_edge[st_rnd(&s) % 6] : st_val(&s);
         a.regs.MACL = st_val(&s);
         a.regs.SR.all = (a.regs.SR.all & ~3u) | (st_rnd(&s) & 3);
         a.regs.PC = tb->pc;
         a.cycles = 1000;
         a.target_cycles = 1000000;
         a.doNotInterrupt = 0;
         a.isAccessingCPUBUS = (st_rnd(&s) & 7) != 0;
         memcpy(&b, &a, sizeof(b));
         rh = (st_rnd(&s) & 1) ? (an >> 10) & 0x3FF : st_rnd(&s) & 0x3FF;
         rl = (st_rnd(&s) & 1) ? (an >> 11) & 0x1FF : st_rnd(&s) & 0x1FF;
         lastHWRamBankCol = rh;
         lastLWRamBankCol = rl;
         krppc_run(&a, tb);
         rha = lastHWRamBankCol;
         rla = lastLWRamBankCol;
         lastHWRamBankCol = rh;
         lastLWRamBankCol = rl;
         tb->fn[0](&b);
         ntr++;
         ns1 += b.regs.SR.part.S;
         nslow += ram || !a.isAccessingCPUBUS;
         if (b.regs.SR.part.S && (lng ? (b.regs.MACH == 0x00007FFFu && b.regs.MACL == 0xFFFFFFFFu) ||
                                         (b.regs.MACH == 0xFFFF8000u && b.regs.MACL == 0)
                                      : b.regs.MACL == 0x7FFFFFFFu || b.regs.MACL == 0x80000000u))
            nsat++;
         if (memcmp(&a, &b, sizeof(a)) || rha != lastHWRamBankCol || rla != lastLWRamBankCol)
         {
            const u8 *p = (const u8 *)&a, *q = (const u8 *)&b;
            for (i = 0; i < (int)sizeof(a) && p[i] == q[i]; i++)
               ;
            snprintf(msg, size, "FAIL: %04x trial %u: byte %d differs; jit MACH:MACL %08x:%08x R%d=%08x R%d=%08x "
                     "cyc %u PC %08x rows %x/%x, handler %08x:%08x %08x %08x cyc %u PC %08x rows %x/%x (SR %x)",
                     w, (unsigned)t, i, (unsigned)a.regs.MACH, (unsigned)a.regs.MACL, n, (unsigned)a.regs.R[n], m,
                     (unsigned)a.regs.R[m], (unsigned)a.cycles, (unsigned)a.regs.PC, (unsigned)rha, (unsigned)rla,
                     (unsigned)b.regs.MACH, (unsigned)b.regs.MACL, (unsigned)b.regs.R[n], (unsigned)b.regs.R[m],
                     (unsigned)b.cycles, (unsigned)b.regs.PC, (unsigned)lastHWRamBankCol,
                     (unsigned)lastLWRamBankCol, (unsigned)b.regs.SR.all);
            goto fail;
         }
      }
   }
   snprintf(msg, size, "ok: %u trials (%u with S = 1, %u saturated, %u through C or the Low Work RAM stub)",
            (unsigned)ntr, (unsigned)ns1, (unsigned)nsat, (unsigned)nslow);
   o = 0;
   goto out;
fail:
   o = 1;
out:
   memcpy(HighWram + 0xF0000, save[0], 256);
   memcpy(LowWram + 0xF0000, save[1], 256);
   lastHWRamBankCol = hw;
   lastLWRamBankCol = lw;
   memset(tb, 0, sizeof(*tb));
   krblk_flush_all();
   return o;
}
