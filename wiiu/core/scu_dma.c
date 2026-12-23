/*  Wii U port of Kronos: the SCU DMA fast path (kr_dma_fast) and the DMA timing the span scheduler reads.

    scu.c's SucDmaExec tries kr_scu_dma_fast first (KR_SCU_DMA_FAST, krhooks.h); 0 leaves the copy to Kronos's own
    loop. Exact: the same units through the same handlers, the same channel state afterwards.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/
#include "scu.h"
#include "memory.h"
#include "sh2core.h"
#include "krhooks.h"

int kr_scu_idle = 1, kr_dma_fast = 1;   /* the SCU fast paths (krfast.h) */
int kr_scu_dsp = 1;                    /* the SCU DSP's fast run (krfast.h); on by default (krmh 12-22: MSHvSF -1.6 ms a frame) */

/* Units (words or longs, as SucDmaExec moves them) the channel still has to move in its current transfer (indirect
   mode: in the current table entry). For the span scheduler: the end event is this many ScuExec cycles away. */
s32 ScuDmaUnitsLeft(const scudmainfo_struct *dma)
{
  const u32 w = dma->WriteAddress & 0x1FFFFFFF, r = dma->ReadAddress & 0x1FFFFFFF;
  s32 unit = 4;
  if (dma->TransferNumber <= 0)
    return 0;
  if (dma->ReadAdd != 0 && ((w >= 0x5A00000 && w < 0x5FF0000) || (r >= 0x5A00000 && r < 0x5FF0000)))
    unit = 2;
  return (dma->TransferNumber + unit - 1) / unit;
}

/* 1 when [a, a + len) lies in one of the RAMs the fast path copies: Work RAM High / Low, sound RAM, VDP1 RAM,
   VDP2 RAM, color RAM (no registers, no A-bus / CS2) */
static int dma_fast_ram(u32 a, u32 len)
{
  static const u32 lo[6] = { 0x6000000, 0x0200000, 0x5A00000, 0x5C00000, 0x5E00000, 0x5F00000 };
  static const u32 hi[6] = { 0x8000000, 0x0300000, 0x5B00000, 0x5C80000, 0x5F00000, 0x5F10000 };
  const u32 s = a & 0x1FFFFFFF, e = s + len;
  int i;
  for (i = 0; i < 6; i++)
    if (s >= lo[i] && e <= hi[i])
      return 1;
  return 0;
}

/* The copies of SucDmaExec (ReadAdd 4) whose units are contiguous (write step = unit) between those RAMs: the same
   units through the same bus-list handlers (Work RAM's done inline: the open-row variable and the access; the
   DMA has no SH-2 context, so no cycles), without DMAMappedMemory*'s per-unit SH2WriteNotify pair, which becomes
   one notify of the whole range at the end (no SH-2 runs in between, the notify is per halfword and idempotent,
   so the entries left are the same). Everything else of the channel (time, addresses, count, the end notify,
   the end interrupt in ScuDmaCheck) is as the generic loop leaves it. 0: not taken (the generic loop runs). */
static int kr_scu_dma_fast(scudmainfo_struct *dma, int *time)
{
  const u32 w0 = dma->WriteAddress & 0x1FFFFFFF, r0 = dma->ReadAddress & 0x1FFFFFFF;
  const dma_wram_handlers *h = &DMAWramHandlers;
  u32 unit, wstep, n, i, ra, wa, start, len;
  s32 k;

  if (dma->ReadAdd == 0 || *time <= 0 || krp_on)
    return 0;
  if (w0 >= 0x5A00000 && w0 < 0x5FF0000) {
    unit = 2; wstep = dma->WriteAdd;
  } else if (r0 >= 0x5A00000 && r0 < 0x5FF0000) {
    unit = 2; wstep = dma->WriteAdd >> 1;
  } else {
    unit = 4; wstep = dma->WriteAdd;
  }
  if (wstep != unit)
    return 0;
  k = dma->TransferNumber > 0 ? (dma->TransferNumber + (s32)unit - 1) / (s32)unit : 1;
  n = (u32)(k < *time ? k : *time);
  len = n * unit;
  if (!dma_fast_ram(dma->ReadAddress, len) || !dma_fast_ram(dma->WriteAddress, len))
    return 0;
  ra = dma->ReadAddress;
  wa = start = dma->WriteAddress;
  if (unit == 2) {
    for (i = 0; i < n; i++, ra += 2, wa += 2) {
      const u32 ri = (ra >> 16) & 0xFFF, wi = (wa >> 16) & 0xFFF;
      const readwordfunc rf = ReadWordList[ri];
      const writewordfunc wf = WriteWordList[wi];
      u16 v;
      if (rf == h->rw[0]) {
        lastHWRamBankCol = (ra >> 10) & 0x3FF;
        v = T2ReadWord(*(MemoryBuffer[ri]), ra & 0xFFFFF);
      } else if (rf == h->rw[1]) {
        lastLWRamBankCol = (ra >> 11) & 0x1FF;
        v = T2ReadWord(*(MemoryBuffer[ri]), ra & 0xFFFFF);
      } else
        v = rf(NULL, *(MemoryBuffer[ri]), ra);
      if (wf == h->ww[0]) {
        lastHWRamBankCol = (wa >> 10) & 0x3FF;
        T2WriteWord(*(MemoryBuffer[wi]), wa & 0xFFFFF, v);
      } else if (wf == h->ww[1]) {
        lastLWRamBankCol = (wa >> 11) & 0x1FF;
        T2WriteWord(*(MemoryBuffer[wi]), wa & 0xFFFFF, v);
      } else
        wf(NULL, *(MemoryBuffer[wi]), wa, v);
    }
  } else {
    for (i = 0; i < n; i++, ra += 4, wa += 4) {
      const u32 ri = (ra >> 16) & 0xFFF, wi = (wa >> 16) & 0xFFF;
      const readlongfunc rf = ReadLongList[ri];
      const writelongfunc wf = WriteLongList[wi];
      u32 v;
      if (rf == h->rl[0]) {
        lastHWRamBankCol = (ra >> 10) & 0x3FF;
        v = T2ReadLong(*(MemoryBuffer[ri]), ra & 0xFFFFF);
      } else if (rf == h->rl[1]) {
        lastLWRamBankCol = (ra >> 11) & 0x1FF;
        v = T2ReadLong(*(MemoryBuffer[ri]), ra & 0xFFFFF);
      } else
        v = rf(NULL, *(MemoryBuffer[ri]), ra);
      if (wf == h->wl[0]) {
        lastHWRamBankCol = (wa >> 10) & 0x3FF;
        T2WriteLong(*(MemoryBuffer[wi]), wa & 0xFFFFF, v);
      } else if (wf == h->wl[1]) {
        lastLWRamBankCol = (wa >> 11) & 0x1FF;
        T2WriteLong(*(MemoryBuffer[wi]), wa & 0xFFFFF, v);
      } else
        wf(NULL, *(MemoryBuffer[wi]), wa, v);
    }
  }
  dma->ReadAddress = ra;
  dma->WriteAddress = wa;
  dma->TransferNumber -= (s32)len;
  *time -= (int)n;
  if (krl_on)
    KRL_TALLY(KRL_C_DMA_FAST, n);
  /* the units' notifies (DMAMappedMemoryWrite*: MSH2 then SSH2) and the loop's end notifies, over the same range.
     The block cores notify both CPUs from any call: one call is their union, one page-range check. */
#ifdef KRONOS_SH2BLK
  if (krblk_on) {
    SH2WriteNotify(MSH2, start, len);
    return 1;
  }
#endif
  SH2WriteNotify(MSH2, start, len);
  SH2WriteNotify(SSH2, start, len);
  if (MSH2->cacheOn == 0) SH2WriteNotify(MSH2, start, len);
  if (SSH2->cacheOn == 0) SH2WriteNotify(SSH2, start, len);
  return 1;
}

void kr_scu_dma_exec(void (*generic)(scudmainfo_struct *, int *), scudmainfo_struct *dma, int *time)
{
  int t0;
  if (kr_dma_fast && kr_scu_dma_fast(dma, time))
    return;
  t0 = *time;
  generic(dma, time);
  if (krl_on && t0 > *time)
    KRL_TALLY(KRL_C_DMA_SLOW, (u32)(t0 - *time));
}
