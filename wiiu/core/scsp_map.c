/*  Wii U port of Kronos: the memory map's entries for sound RAM and the SCSP registers (memory.c installs them in
    port builds). Core 1 syncs with the sound frame first (KR_SCSP_SYNC, scsp.c ScspFrameStart); the sound thread
    calls the functions themselves.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/
#include "scsp.h"
#include "krhooks.h"

int kr_scsp_sync = 1, kr_scsp_ovl;   /* the sound frame (krfast.h) */
unsigned kr_scsp_miss;
int kr_scsp_req = 1;   /* skip the SCU waits the sound frame cannot answer (krfast.h) */
volatile int kr_scsp_reqpossible = 1;
unsigned kr_scsp_reqskip, kr_scsp_reqmiss;
static unsigned reqskip0;   /* kr_scsp_reqskip at the sound frame's start */

/* the sound request check (krhooks.h KR_SCSP_REQ_FRAME_*, scsp.c ScspFrameStart / ScspSyncFrameSlow) */
void kr_scsp_req_frame_start(u32 mcieb)
{
   kr_scsp_reqpossible = mcieb != 0;
   reqskip0 = kr_scsp_reqskip;
}

void kr_scsp_req_frame_sync(int n)
{
   if (n > 0 && kr_scsp_reqskip != reqskip0) {
      kr_scsp_reqmiss++;   /* a skipped wait would have seen this request: not exact */
      kr_scsp_miss++;
   }
}

u8 FASTCALL SoundRamReadByteMap(SH2_struct *c, u8 *m, u32 a) { KR_SCSP_SYNC(); return SoundRamReadByte(c, m, a); }
u16 FASTCALL SoundRamReadWordMap(SH2_struct *c, u8 *m, u32 a) { KR_SCSP_SYNC(); return SoundRamReadWord(c, m, a); }
u32 FASTCALL SoundRamReadLongMap(SH2_struct *c, u8 *m, u32 a) { KR_SCSP_SYNC(); return SoundRamReadLong(c, m, a); }
void FASTCALL SoundRamWriteByteMap(SH2_struct *c, u8 *m, u32 a, u8 v) { KR_SCSP_SYNC(); SoundRamWriteByte(c, m, a, v); }
void FASTCALL SoundRamWriteWordMap(SH2_struct *c, u8 *m, u32 a, u16 v) { KR_SCSP_SYNC(); SoundRamWriteWord(c, m, a, v); }
void FASTCALL SoundRamWriteLongMap(SH2_struct *c, u8 *m, u32 a, u32 v) { KR_SCSP_SYNC(); SoundRamWriteLong(c, m, a, v); }
u8 FASTCALL scsp_r_b_map(SH2_struct *c, u8 *m, u32 a) { KR_SCSP_SYNC(); return scsp_r_b(c, m, a); }
u16 FASTCALL scsp_r_w_map(SH2_struct *c, u8 *m, u32 a) { KR_SCSP_SYNC(); return scsp_r_w(c, m, a); }
u32 FASTCALL scsp_r_d_map(SH2_struct *c, u8 *m, u32 a) { KR_SCSP_SYNC(); return scsp_r_d(c, m, a); }
void FASTCALL scsp_w_b_map(SH2_struct *c, u8 *m, u32 a, u8 d) { KR_SCSP_SYNC(); scsp_w_b(c, m, a, d); }
void FASTCALL scsp_w_w_map(SH2_struct *c, u8 *m, u32 a, u16 d) { KR_SCSP_SYNC(); scsp_w_w(c, m, a, d); }
void FASTCALL scsp_w_d_map(SH2_struct *c, u8 *m, u32 a, u32 d) { KR_SCSP_SYNC(); scsp_w_d(c, m, a, d); }
