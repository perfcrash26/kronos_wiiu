/*  Wii U port of Kronos: the run-time switches of the port's exact fast paths and of the sound frame, for the core
    (through krhooks.h) and the frontends. All default on; kronos_bench sets them per run.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/
#ifndef KRFAST_H
#define KRFAST_H

extern int kr_scu_idle;	/* scu.c: skip whole turns of the SCU DSP idle loop NOP / JMP self / NOP (wiiu/core/scu_dma.c) */
extern int kr_dma_fast;	/* scu.c: SCU DMA fast path for contiguous RAM-to-RAM copies, idle channels skipped (wiiu/core/scu_dma.c) */
/* scu.c: the SCU DSP's fast run (ScuDspExecFast: the same machine, every effect in the same order; the idle loop in closed
   form from each of its positions). Default 1 (bench key scudsp=0 turns it off; krmh on the console: MSHvSF -1.6 ms,
   Sonic R -0.7 ms a frame, the same hashes) (wiiu/core/scu_dma.c) */
extern int kr_scu_dsp;
/* scsp.c: the sound frame beside the emulation frame: core 1 waits for the frame's sound work only at its first
   access to the sound side (or the frame's end), not at the frame's start (wiiu/core/scsp_map.c).
   kr_scsp_ovl: this frame's sound work may still be running; kr_scsp_miss: frames that were not exact: the CD audio
   level prediction was wrong, or a SOUND_REQ followed a skipped wait (must stay 0) */
extern int kr_scsp_sync, kr_scsp_ovl;
extern unsigned kr_scsp_miss;
/* The SCU sites that only look for a deferred SOUND_REQ (scu.c, KR_SCSP_SYNC_REQ) wait for the sound frame
   only if it can raise one: kr_scsp_reqpossible = MCIEB != 0 at the frame start, or MCIEB written since (sound
   thread). kr_scsp_req: the switch (default 1); kr_scsp_reqskip: waits skipped; kr_scsp_reqmiss: frames whose
   sound frame raised a SOUND_REQ after a skip (not exact, also counted in kr_scsp_miss; must stay 0) */
extern int kr_scsp_req;
extern volatile int kr_scsp_reqpossible;
extern unsigned kr_scsp_reqskip, kr_scsp_reqmiss;
int ScspFrameStart(unsigned long long cycles);
void ScspSyncFrameSlow(int at_end);

#endif
