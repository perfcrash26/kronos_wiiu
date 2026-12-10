/*  Wii U port of Kronos: the live state that save states leave out (system timing, each SH-2), for
    wiiu/common/state_ext.h: a run that loads a state goes on as the run that saved it.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/
#include <string.h>
#include "sh2core.h"
#include "yabause.h"
#include "krhooks.h"

/* Wii U port: an SH-2's live state that SH2SaveState leaves out and SH2LoadState's SH2Reset clears (pending
   interrupts, the watchdog, sleep, the cycle fractions and interrupt timing), for wiiu/common/state_ext.h: a run that
   loads a state goes on as the run that saved it. buf NULL: the size; save 1: copy out, 0: copy in. */
typedef struct {
   intc_s intc;
   u8 intVector, intPriority, isSleeping, doNotInterrupt, isAccessingCPUBUS, isAccessingVram, isBlocked, pad;
   s16 branchDepth;
   int wdt_isenable, wdt_isinterval;
   u32 wdt_leftover, wdt_shift;
   u32 cycleFrac, cycleLost, interruptReturnAddress, itTriggerCycles, frtcycles, wdtcycles, blockingMask;
   int cdiff;
} sh2_extra;

static u32 SH2StateExtra(SH2_struct *c, void *buf, int save)
{
   sh2_extra v;
   if (!buf)
      return sizeof(v);
   if (save) {
      memset(&v, 0, sizeof(v));
      v.intc = c->intc;
      v.intVector = c->intVector;
      v.intPriority = c->intPriority;
      v.isSleeping = c->isSleeping;
      v.doNotInterrupt = c->doNotInterrupt;
      v.isAccessingCPUBUS = c->isAccessingCPUBUS;
      v.isAccessingVram = c->isAccessingVram;
      v.isBlocked = c->isBlocked;
      v.branchDepth = c->branchDepth;
      v.wdt_isenable = c->wdt.isenable;
      v.wdt_isinterval = c->wdt.isinterval;
      v.wdt_leftover = c->wdt.leftover;
      v.wdt_shift = c->wdt.shift;
      v.cycleFrac = c->cycleFrac;
      v.cycleLost = c->cycleLost;
      v.interruptReturnAddress = c->interruptReturnAddress;
      v.itTriggerCycles = c->itTriggerCycles;
      v.frtcycles = c->frtcycles;
      v.wdtcycles = c->wdtcycles;
      v.blockingMask = c->blockingMask;
      v.cdiff = c->cdiff;
      memcpy(buf, &v, sizeof(v));
   } else {
      memcpy(&v, buf, sizeof(v));
      c->intc = v.intc;
      c->intVector = v.intVector;
      c->intPriority = v.intPriority;
      c->isSleeping = v.isSleeping;
      c->doNotInterrupt = v.doNotInterrupt;
      c->isAccessingCPUBUS = v.isAccessingCPUBUS;
      c->isAccessingVram = v.isAccessingVram;
      c->isBlocked = v.isBlocked;
      c->branchDepth = v.branchDepth;
      c->wdt.isenable = v.wdt_isenable;
      c->wdt.isinterval = v.wdt_isinterval;
      c->wdt.leftover = v.wdt_leftover;
      c->wdt.shift = v.wdt_shift;
      c->cycleFrac = v.cycleFrac;
      c->cycleLost = v.cycleLost;
      c->interruptReturnAddress = v.interruptReturnAddress;
      c->itTriggerCycles = v.itTriggerCycles;
      c->frtcycles = v.frtcycles;
      c->wdtcycles = v.wdtcycles;
      c->blockingMask = v.blockingMask;
      c->cdiff = v.cdiff;
   }
   return sizeof(v);
}
u32 MSH2StateExtra(void *buf, int save) { return SH2StateExtra(MSH2, buf, save); }
u32 SSH2StateExtra(void *buf, int save) { return SH2StateExtra(SSH2, buf, save); }
/* Wii U port: the SMPC clock runs on frame_count (smpc.c), which states do not keep: a replayed scene sets the
   recorder's count after its load (kronos_bench replay=) */
void YabauseSetFrameCount(u32 n) {
  yabsys.frame_count = n;
}

/* Wii U port: the system timing that save states leave out (the frame count, the fractional microseconds, VDP1's
   cycle budget, the slave CPU's run flag), for wiiu/common/state_ext.h. buf NULL: the size; save 1: out, 0: in. */
u32 YabauseStateExtra(void *buf, int save) {
  struct { u32 frame_count, UsecFrac; int vdp1cycles; u8 IsSSH2Running; } v;
  if (!buf)
    return sizeof(v);
  if (save) {
    memset(&v, 0, sizeof(v));
    v.frame_count = yabsys.frame_count;
    v.UsecFrac = yabsys.UsecFrac;
    v.vdp1cycles = yabsys.vdp1cycles;
    v.IsSSH2Running = yabsys.IsSSH2Running;
    memcpy(buf, &v, sizeof(v));
  } else {
    memcpy(&v, buf, sizeof(v));
    yabsys.frame_count = v.frame_count;
    yabsys.UsecFrac = v.UsecFrac;
    yabsys.vdp1cycles = v.vdp1cycles;
    yabsys.IsSSH2Running = v.IsSSH2Running;
  }
  return sizeof(v);
}
