/*  Wii U port of Kronos: the port's hooks in the emulator core, in one place.

    Every core file the port changes includes this header. Port builds (wiiu/kronos.mk defines KRONOS_NULLVID, and
    KRONOS_SH2BLK for the SH-2 block cache, KRONOS_SCHED for the span scheduler) get:
      - the sound frame beside the emulation frame (KR_SCSP_*, scsp.c) and the switches of the port's exact fast
        paths (krfast.h: kr_scu_idle, kr_dma_fast, kr_scsp_sync);
      - no copy of the vertical cell-scroll table per line (KR_VDP2_CELL_SCROLL, vdp2.c): nothing reads it;
      - the block cache's table hooks (krblk.h) and the span scheduler (krsched.h, KRONOS_SCHED);
      - with KR_MEASURE=1 (wiiu/kronos.mk) the measurement tools, all off unless a frontend turns them on: the time
        ledger KRL_* / krl_* (krledger.h), the event counters krp_* (krprobe.h) and the guest profiler krprof_*
        (krprof.h), the graphics census KRC_* (krcensus.h), the record for the replay harness KRPLAY_* (krplay.h), the F5
        measurement KRWHY_* (krwhy.h). With KR_MEASURE=0 (the player's release build) their hooks compile to nothing.
    Other builds get stand-ins that do nothing, so the core builds and runs as upstream.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/
#ifndef KRHOOKS_H
#define KRHOOKS_H

#ifdef KRONOS_NULLVID
#include "scu.h"
#include "memory.h"
#include "krfast.h"
#include "krsndpos.h"
/* the measurement's declarations; with KR_MEASURE=0 krl_on / krp_on / krprof_on are the constant 0 there */
#include "krledger.h"
#include "krprobe.h"
#include "krprof.h"
#include "krcensus.h"
#include "krplay.h"
#include "krwhy.h"

/* --- what the port adds to the core, in wiiu/core --- */
/* scu_dma.c: SucDmaExec's copy, the fast path (kr_dma_fast) first, else Kronos's loop (generic) */
void kr_scu_dma_exec(void (*generic)(scudmainfo_struct *, int *), scudmainfo_struct *dma, int *time);
#define KR_SCU_DMA_EXEC(generic, dma, time) kr_scu_dma_exec((generic), (dma), (time))
/* scu_dma.c: units the channel still has to move in its current transfer (0: none), for the span scheduler */
s32 ScuDmaUnitsLeft(const scudmainfo_struct *dma);
/* scu.c: may the sound frame's SOUND_REQs reach the SCU later in the frame with the same effect (scsp.c) */
int ScuSoundReqDeferrable(void);
/* memory.c: Kronos's own Work RAM handlers, [0] High / [1] Low, and the open row of each RAM (scu_dma.c does what
   the handlers do inline where the bus lists still hold them; the recompiler keeps the open row too) */
typedef struct {
   readwordfunc rw[2];
   readlongfunc rl[2];
   writewordfunc ww[2];
   writelongfunc wl[2];
} dma_wram_handlers;
extern const dma_wram_handlers DMAWramHandlers;
extern u32 lastHWRamBankCol, lastLWRamBankCol;
/* state_extra.c: the live state that save states leave out (wiiu/common/state_ext.h); the frame count that
   drives the SMPC clock, which a replayed scene sets after its load */
void YabauseSetFrameCount(u32 n);
u32 YabauseStateExtra(void *buf, int save);
u32 MSH2StateExtra(void *buf, int save);
u32 SSH2StateExtra(void *buf, int save);
/* scsp_map.c: the memory map's entries for sound RAM and the SCSP registers: the sound frame is synced first */
u8 FASTCALL SoundRamReadByteMap(SH2_struct *c, u8 *m, u32 a);
u16 FASTCALL SoundRamReadWordMap(SH2_struct *c, u8 *m, u32 a);
u32 FASTCALL SoundRamReadLongMap(SH2_struct *c, u8 *m, u32 a);
void FASTCALL SoundRamWriteByteMap(SH2_struct *c, u8 *m, u32 a, u8 v);
void FASTCALL SoundRamWriteWordMap(SH2_struct *c, u8 *m, u32 a, u16 v);
void FASTCALL SoundRamWriteLongMap(SH2_struct *c, u8 *m, u32 a, u32 v);
u8 FASTCALL scsp_r_b_map(SH2_struct *c, u8 *m, u32 a);
u16 FASTCALL scsp_r_w_map(SH2_struct *c, u8 *m, u32 a);
u32 FASTCALL scsp_r_d_map(SH2_struct *c, u8 *m, u32 a);
void FASTCALL scsp_w_b_map(SH2_struct *c, u8 *m, u32 a, u8 d);
void FASTCALL scsp_w_w_map(SH2_struct *c, u8 *m, u32 a, u16 d);
void FASTCALL scsp_w_d_map(SH2_struct *c, u8 *m, u32 a, u32 d);

/* the sound frame (scsp.c): sync with it before an access to the sound side; may it run beside this frame (1); the
   frame's end */
#define KR_SCSP_SYNC() do { if (kr_scsp_ovl) ScspSyncFrameSlow(0); } while (0)
/* the SCU sites that only look for a deferred sound request: no wait while the sound frame cannot raise one; none in a
   frame whose requests come at their positions (B9b-2: those due are out already) */
#define KR_SCSP_SYNC_REQ() do { if (kr_scsp_ovl) { if (kr_sp_req_on) kr_sp_st.reqsite++; \
   else if (kr_scsp_req && !kr_scsp_reqpossible) kr_scsp_reqskip++; else ScspSyncFrameSlow(0); } } while (0)
/* the sound side wrote MCIEB: this sound frame may raise a SOUND_REQ from now on */
#define KR_SCSP_MCIEB_SET() (kr_scsp_reqpossible = 1)
/* scsp_map.c: at the sound frame's start, can it raise a SOUND_REQ (MCIEB != 0); at its sync, did a skipped
   wait miss one of its n requests (kr_scsp_reqmiss: not exact, the bench reports it) */
void kr_scsp_req_frame_start(u32 mcieb);
void kr_scsp_req_frame_sync(int n);
#define KR_SCSP_REQ_FRAME_START(mcieb) kr_scsp_req_frame_start(mcieb)
#define KR_SCSP_REQ_FRAME_SYNC(n) kr_scsp_req_frame_sync(n)
#define KR_SCSP_FRAME_START(cycles) ScspFrameStart(cycles)
#define KR_SCSP_FRAME_END() do { if (kr_scsp_ovl) ScspSyncFrameSlow(1); if (kr_scsp_pos) kr_sp_frame_end(); } while (0)
/* B9b-2 (scsp_pos.c, krsndpos.h): the frame start decides (1: overlap with SOUND_REQ unmasked); a SOUND_REQ of the
   sound side held for its position (1); a deciline d of ndec starts (the requests due by it); the sound thread's
   step / frame done; the sound side wrote sound RAM at a; ScspSyncFrameSlow is past its wait */
#define KR_SCSP_POS_FRAME(defer, cycles, carry) kr_sp_frame_start((defer), (cycles), (carry))
#define KR_SCSP_POS_REQ() kr_sp_sound_req()
#define KR_SCSP_POS(d, ndec) do { if (kr_sp_req_on) kr_sp_pos((d), (ndec)); } while (0)
#define KR_SCSP_POS_SAMPLE() do { if (kr_sp_req_on) kr_sp_sample_done(); } while (0)
#define KR_SCSP_POS_FRAME_DONE() do { if (kr_sp_req_on) kr_sp_frame_done(); } while (0)
#define KR_SCSP_SND_TAG(a) do { if (kr_scsp_pos) kr_sp_tag(a); } while (0)
#define KR_SCSP_POS_SYNCED(at_end) kr_sp_synced(at_end)
/* vdp2.c Vdp2HBlankIN: copy the vertical cell-scroll table per line into cell_scroll_data (upstream: 1). Off: the GX2
   renderer reads the table from its VRAM copy (gxr_vdp2.c) and nothing reads cell_scroll_data */
#define KR_VDP2_CELL_SCROLL 0
#else
#define KR_SCU_DMA_EXEC(generic, dma, time) (generic)((dma), (time))
#define KR_SCSP_SYNC() ((void)0)
#define KR_SCSP_SYNC_REQ() ((void)0)
#define KR_SCSP_MCIEB_SET() ((void)0)
#define KR_SCSP_REQ_FRAME_START(mcieb) ((void)0)
#define KR_SCSP_REQ_FRAME_SYNC(n) ((void)0)
#define KR_SCSP_FRAME_START(cycles) 0
#define KR_SCSP_FRAME_END() ((void)0)
#define KR_SCSP_POS_FRAME(defer, cycles, carry) 0
#define KR_SCSP_POS_REQ() 0
#define KR_SCSP_POS(d, ndec) ((void)0)
#define KR_SCSP_POS_SAMPLE() ((void)0)
#define KR_SCSP_POS_FRAME_DONE() ((void)0)
#define KR_SCSP_SND_TAG(a) ((void)0)
#define KR_SCSP_POS_SYNCED(at_end) ((void)0)
#define KR_VDP2_CELL_SCROLL 1
#endif

#if defined(KRONOS_NULLVID) && KR_MEASURE
/* --- the measurement --- */
/* the SH-2 that runs now, for the profiler's sampler */
#define KRL_CPU(sh) (krl_cur_sh2 = (sh))
/* a counter of the ledger */
#define KRL_COUNT(c, n) do { if (krl_on) krl_cnt[c] += (n); } while (0)
/* the deciline loop (yabause.c): its VDP events, then its CPUs */
#define KRL_DECILINE_BEGIN() do { if (krl_on) krl_deciline_begin(); KRL_PHASE(KRL_VDP_EVENTS); } while (0)
#define KRL_CPUS_BEGIN() do { if (krl_on) krl_cpus_begin(); } while (0)
#define KRL_CPUS_END() do { if (krl_on) krl_cpus_end(); } while (0)
/* one lockstep step of n cycles, run by the measurement (1) or left to the loop (0) */
#define KRL_LOCKSTEP_STEP(exec, n) ((krl_on | krp_on) && krl_lockstep_step((exec), (n)))
/* this cycle-loop iteration is timed: its parts add to the ledger (KRL_PART_*: start, part done, restart) */
#define KRL_SAMPLING() krl_samp
#define KRL_PART_START(timed) uint64_t krl_part_t = (timed) ? krl_now() : 0
#define KRL_PART(timed, cat) do { if (timed) { const uint64_t n_ = krl_now(); krl_acc[cat] += (n_ - krl_part_t) * 16; krl_part_t = n_; } } while (0)
#define KRL_PART_MARK(timed) do { if (timed) krl_part_t = krl_now(); } while (0)
/* the SCU DSP's run (scu.c ScuExec): timed, and per program for the profiler */
#define KRL_SCU_DSP(exec, n) do { if (krl_on) krl_cnt[KRL_C_DSP_CALLS]++; \
   if (UNLIKELY(krprof_on)) krl_scu_dsp_prof((exec), (n)); else KRL_TIME(KRL_SCU_DSP, (exec)(n)); } while (0)
/* the SCU DSP's program RAM was written (the profiler names programs by their contents) */
#define KR_DSP_DIRTY() (kr_dsp_pdirty = 1)
/* an SH-2 access to the sound side (scsp.c; the SCSP's own 68000 / DMA pass no context) */
#define KRL_SND(ctx) do { if (ctx) krl_snd_access(); } while (0)
/* the graphics census (krcensus.h, bench census=1): a VDP1 command-table entry walked; a CPU read of the VDP1 framebuffer */
#define KRC_VDP1_ENTRY() do { if (UNLIKELY(krc_on)) krc_vdp1_entry(); } while (0)
#define KRC_FB_READ(addr) do { if (UNLIKELY(krc_on)) krc_fb_read(addr); } while (0)
/* the record for the replay harness (krplay.h), sh2core.c: a slice begins / ended; Work RAM is being written; an
   interrupt is told to the core (before, after); the run function as a field of the record (SH2Get / SetBlockable,
   from the two static run functions of sh2core.c) */
#define KRPLAY_BEGIN(sh, cycles) do { if (__builtin_expect(krplay_on, 0)) krplay_begin((sh), (cycles)); } while (0)
#define KRPLAY_END(sh) do { if (__builtin_expect(krplay_on, 0)) krplay_end(sh); } while (0)
#define KRPLAY_RAM(start, length) do { if (__builtin_expect(krplay_on, 0)) krplay_ram((start), (length)); } while (0)
#define KRPLAY_IRQ(sh) do { if (__builtin_expect(krplay_on, 0)) krplay_irq(sh); } while (0)
#define KRPLAY_TOLD(sh) do { if (__builtin_expect(krplay_on, 0)) krplay_told(sh); } while (0)
#define KRPLAY_SH2_RUNFN(blockable, standard) \
   int SH2GetBlockable(const SH2_struct *context) { return context->SH2InterruptibleExec == (blockable); } \
   void SH2SetBlockable(SH2_struct *context, int on) { context->SH2InterruptibleExec = on ? (blockable) : (standard); }
/* F5 measurement (krwhy.h), memory.c: the writer of the SH2WriteNotify under way (a CPU store: its PC), then done */
#define KRWHY_SRC(s, pc) do { if (__builtin_expect(krwhy_on, 0)) { krwhy_src = (s); krwhy_wpc = (pc); } } while (0)
#define KRWHY_SRC_DONE() do { if (__builtin_expect(krwhy_on, 0)) krwhy_src = KRW_W_NOTIFY; } while (0)
#else
/* --- no measurement: the hooks do nothing --- */
#ifndef KRONOS_NULLVID
#define KRL_TIME(cat, stmt) do { stmt; } while (0)
#define KRL_PHASE(cat) ((void)0)
#define krl_on 0
#define krp_on 0
#define krprof_on 0
#define KRL_TALLY(c, n) ((void)0)
#endif
#define KRL_CPU(sh) ((void)0)
#define KRL_COUNT(c, n) ((void)0)
#define KRL_DECILINE_BEGIN() ((void)0)
#define KRL_CPUS_BEGIN() ((void)0)
#define KRL_CPUS_END() ((void)0)
#define KRL_LOCKSTEP_STEP(exec, n) 0
#define KRL_SAMPLING() 0
#define KRL_PART_START(timed) (void)(timed)
#define KRL_PART(timed, cat) ((void)0)
#define KRL_PART_MARK(timed) ((void)0)
#define KRL_SCU_DSP(exec, n) (exec)(n)
#define KR_DSP_DIRTY() ((void)0)
#define KRL_SND(ctx) ((void)0)
#define krl_frame_begin() ((void)0)
#define krl_frame_end() ((void)0)
#define krp_mem(ctx, addr, size, write) ((void)0)
#define krp_int_raise(sh, src) ((void)0)
#define krp_int_take(sh) ((void)0)
#define krp_int_notify(sh) ((void)0)
#define krp_ic(writer, target) ((void)0)
#define krp_scu_int(id, vec) ((void)0)
#define krp_vdp1_cmd(t, cyc) ((void)0)
#define krp_vdp1_walk() ((void)0)
#define KRC_VDP1_ENTRY() ((void)0)
#define KRC_FB_READ(addr) ((void)0)
#define KRPLAY_BEGIN(sh, cycles) ((void)0)
#define KRPLAY_END(sh) ((void)0)
#define KRPLAY_RAM(start, length) ((void)0)
#define KRPLAY_IRQ(sh) ((void)0)
#define KRPLAY_TOLD(sh) ((void)0)
#define KRPLAY_SH2_RUNFN(blockable, standard)
#define KRWHY_SRC(s, pc) ((void)0)
#define KRWHY_SRC_DONE() ((void)0)
#endif

#ifdef KRONOS_SH2BLK
#include "krblk.h"
/* sh2int.c: an interpreter table entry changed (a hook written, a handler decoded) */
#define KRBLK_TOUCH(cpu, id, idx) do { if (krblk_on) krblk_touch((cpu), (id), (idx)); } while (0)
#define KRBLK_DECODED(cpu, id, idx) do { if (krblk_on) krblk_decoded((cpu), (id), (idx)); } while (0)
#else
#define KRBLK_TOUCH(cpu, id, idx) ((void)0)
#define KRBLK_DECODED(cpu, id, idx) ((void)0)
#endif

#ifdef KRONOS_SCHED
#include "krsched.h"   /* the span scheduler's hooks in memory.c, sh2core.c and yabause.c */
#endif

#endif
