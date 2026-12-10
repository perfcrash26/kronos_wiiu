/*  Wii U port of Kronos: the run-time switches of the port's exact fast paths and of the sound frame, for the core
    (through krhooks.h) and the frontends. All default on; kronos_bench sets them per run.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/
#ifndef KRFAST_H
#define KRFAST_H

extern int kr_scu_idle;	/* scu.c: skip whole turns of the SCU DSP idle loop NOP / JMP self / NOP (wiiu/core/scu_dma.c) */
extern int kr_dma_fast;	/* scu.c: SCU DMA fast path for contiguous RAM-to-RAM copies, idle channels skipped (wiiu/core/scu_dma.c) */
/* scsp.c: the sound frame beside the emulation frame: core 1 waits for the frame's sound work only at its first
   access to the sound side (or the frame's end), not at the frame's start (wiiu/core/scsp_map.c).
   kr_scsp_ovl: this frame's sound work may still be running; kr_scsp_miss: frames whose CD audio level prediction
   was wrong (must stay 0) */
extern int kr_scsp_sync, kr_scsp_ovl;
extern unsigned kr_scsp_miss;
int ScspFrameStart(unsigned long long cycles);
void ScspSyncFrameSlow(int at_end);

#endif
