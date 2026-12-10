/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Emulation-thread time ledger (ledger=1 in kronos_bench): timebase stamps around each part of YabauseEmulate's
 * line loop and the frontend's frame, summing to wall time. Off by default:
 * one branch per site. Also tells the PC sampler which SH-2 is running and its guest PC (busy-wait loops show as a
 * few hot guest PCs). */
#ifndef KRLEDGER_H
#define KRLEDGER_H
#include <stdint.h>

enum {
	KRL_SH2,	/* both SH-2s and the SCU, the deciline's cycle loop (VDP1 command work started by register writes is in here) */
	KRL_VDP_EVENTS,	/* VIDCore->setupFrame and the H/V blank handlers (VDP1/VDP2 emulation, the recorder's frame events) */
	KRL_SMPC,
	KRL_CD,		/* Cs2Exec: the CD block */
	KRL_SCSP_WAIT,	/* SyncCPUtoSCSP: waiting for the sound thread (core 2) */
	KRL_EMU_TOTAL,	/* all of YabauseEmulate; the report adds emu_other = total minus the five above */
	KRL_FRONT_AUDIO,	/* the frontend's audio callback (AX push) */
	KRL_FRONT_VIDEO,	/* the frontend's video callback */
	/* parts of the above, for the fractions a change could remove */
	KRL_SH2_M, KRL_SH2_S,	/* time in the block core's exec per CPU (slices) */
	KRL_IDLE_M, KRL_IDLE_S,	/* of that: slices spent entirely in a busy-wait loop block */
	KRL_SCU_DSP,		/* ScuDspExec */
	KRL_SCSP_WORK,		/* core 2: the sound thread's work for a frame (from its cycles to its post) */
	KRL_SCSP_PROJ,		/* projected core-1 wait if it waited only at its first sound access of a frame */
	/* the cycle loop split (one iteration in 16 timed, scaled; yabause.c / sh2core.c): per-CPU sh2ExecuteSync,
	   ScuExec (incl. the DSP), and inside SH2Exec the CPU core's run and the on-chip FRT / WDT / DMA after it.
	   loop overhead = sh2_scu - (lp_m + lp_s + lp_scu); wrapper = lp_m + lp_s - core - onchip */
	KRL_LP_M, KRL_LP_S, KRL_LP_SCU, KRL_LP_CORE, KRL_LP_ONCHIP,
	/* the recompiler's own work (every call timed, inside sh2_m / sh2_s): code-area writes (codegen mode switches,
	   copy, cache flush / invalidate), compiles (including their commit) and whole flushes */
	KRL_JIT_COMMIT, KRL_JIT_COMPILE, KRL_JIT_FLUSH,
	/* splits of the block core's time. In krblk_exec's timed slices (one in 16 per CPU, scaled): the
	   interrupt check at the slice entry, generated code (krppc_run, with the C it calls), table calls (hooks);
	   the dispatcher = sh2_m + sh2_s - these - the compiles. */
	KRL_SL_INT, KRL_SL_GEN, KRL_SL_TBL,
	/* the VDP event part of the deciline (inside vdp_events): VIDCore->setupFrame, Vdp1HBlankIN (the VDP1 walk
	   started per line), Vdp2HBlankIN (the per-line register snapshot), the other line hooks (start of the visible
	   line, H-blank-IN interrupt), the V-blank hooks (VDP2 draw / sync, frame change) */
	KRL_EV_SETUP, KRL_EV_LINE1, KRL_EV_LINE2, KRL_EV_LINEO, KRL_EV_VBL,
	/* VDP1 wherever it runs (line hooks or register writes): the command-table walk (Vdp1Draw), and inside it the
	   renderer's per-command recording (VIDCore->Vdp1*Draw) */
	KRL_V1_WALK, KRL_V1_REC,
	/* ScuExec's parts in the timed loop iterations (scaled): interrupt evaluation, the three DMA channels, timer 1;
	   SH2WriteNotify (one call in 16 timed, scaled) */
	KRL_SCU_INT, KRL_SCU_DMA, KRL_SCU_TMR, KRL_NOTIFY,
	KRL_N
	/* the report adds outside_emu = wall minus emu_total (retro_run around the emulation, the bench's own work,
	   pacing); front_audio / front_video are reported as measured, wherever the core calls them from */
};

enum {	/* counters (per report window) */
	KRL_C_SLICES_M, KRL_C_SLICES_S, KRL_C_IDLE_SLICES_M, KRL_C_IDLE_SLICES_S,
	KRL_C_CYC_M, KRL_C_CYC_S, KRL_C_IDLE_CYC_M, KRL_C_IDLE_CYC_S,
	KRL_C_NOTIFY_CALLS, KRL_C_NOTIFY_HALFWORDS, KRL_C_NOTIFY_HITS,
	KRL_C_SND_ACCESS, KRL_C_SND_FRAMES_TOUCHED, KRL_C_SND_REQ, KRL_C_SND_REQ_UNMASKED, KRL_C_CDDA_BYTES,
	KRL_C_DSP_CALLS, KRL_C_FRAMES, KRL_C_SNDREQ_OPEN_FRAMES, KRL_C_DSP_IDLE_TURNS,
	/* the sound frame beside the emulation frame: frames started without waiting for the sound frame, of them the ones that waited before their end
	   (a sync point), CD sectors staged */
	KRL_C_OVL_FRAMES, KRL_C_OVL_MIDSYNC, KRL_C_CDDA_STAGED,
	/* recompiler churn: code-area commits and their words, compiles; block discards by cause (a write into the
	   block's code, the same code entered through another mirror, discarded from outside); whole flushes by cause
	   (block pool full, code area full, other) and the blocks still live at those flushes */
	KRL_C_COMMITS, KRL_C_COMMIT_WORDS, KRL_C_COMPILES,
	KRL_C_DISC_TOUCH, KRL_C_DISC_MIRROR, KRL_C_DISC_OTHER,
	KRL_C_FLUSH_POOL, KRL_C_FLUSH_CC, KRL_C_FLUSH_OTHER, KRL_C_LIVE_AT_FLUSH,
	/* block pool: sweeps of a full pool for slots of discarded blocks, and new blocks built in such slots */
	KRL_C_POOL_SWEEPS, KRL_C_POOL_REUSED,
	/* generated code: entries from the dispatcher, and how it came back: by a direct jump not linked yet, at the
	   end of the slice (loop test), anything else (jump to a register, a handler changed PC, a stop) */
	KRL_C_GEN_RUNS, KRL_C_EXIT_UNLINKED, KRL_C_EXIT_SLICE, KRL_C_EXIT_OTHER,
	/* SH2WriteNotify calls the filter skipped; SCU DMA units (longs / words) moved by the fast path and by
	   the generic one */
	KRL_C_NOTIFY_SKIPPED, KRL_C_DMA_FAST, KRL_C_DMA_SLOW,
	/* a full pool of live blocks evicts a window of them (times, blocks) before it flushes everything */
	KRL_C_POOL_EVICTS, KRL_C_POOL_EVICTED,
	/* on-chip register reads by the SH-2s (OnchipRead*, the FRT polls); closed-form
	   count loops (dt Rn; bf self) run by generated code: times and iterations collapsed. The span scheduler (krsched.h):
	   quanta run, cut by a master input-capture write / register write / store into a page the slave watches, quanta
	   held at 32 by an active SCU DMA / a hot window, hot windows started; sleeps of a CPU (0 for now) */
	KRL_C_ONCHIP_RD, KRL_C_LOOP_RUNS, KRL_C_LOOP_ITERS, KRL_C_QUANTA, KRL_C_CUT_IC, KRL_C_CUT_REG, KRL_C_CUT_WATCH,
	KRL_C_Q32_DMA, KRL_C_Q32_HOT, KRL_C_SLEEPS,
	KRL_C_N
};
#if KR_MEASURE
extern int krl_on;
extern int krl_samp;	/* this cycle-loop iteration is timed (1 in 16, set by yabause.c) */
#else
/* KR_MEASURE=0 (wiiu/kronos.mk): the ledger is not built in; what these guard drops out at compile time */
#define krl_on 0
#define krl_samp 0
#endif
extern uint64_t krl_acc[KRL_N];
extern uint64_t krl_cnt[KRL_C_N];
extern volatile uint64_t krl_scsp_work_last;	/* core 2 writes it before posting the frame */
/* frame hooks (yabause.c): begin after the SCSP sync, end at the frame's end; krl_snd_access from the SH-2 side of
   the SCSP bus functions */
void krl_frame_begin(void);
void krl_frame_end(void);
void krl_snd_access(void);
/* the deciline loop (yabause.c, krhooks.h KRL_DECILINE_BEGIN / KRL_CPUS_BEGIN / KRL_CPUS_END / KRL_LOCKSTEP_STEP) */
void krl_deciline_begin(void);
void krl_cpus_begin(void);
void krl_cpus_end(void);
struct SH2_struct_s;
int krl_lockstep_step(void (*exec)(struct SH2_struct_s *sh, int cycles), int n);
/* scu.c ScuExec, with the profiler on: the SCU DSP run exec(n), timed, its time and steps per DSP program */
void krl_scu_dsp_prof(void (*exec)(uint32_t), uint32_t n);
/* the second report line: the parts and counters ("name=value ...") */
void krl_report2(char *buf, unsigned size);
extern volatile const void *krl_cur_sh2;	/* the SH-2 in sh2ExecuteSync (SH2_struct *), NULL between */

uint64_t krl_now(void);
uint64_t krl_ticks_per_ms(void);
/* the guest PC of the running SH-2 (0 none); *which = 1 master, 2 slave, 0 none. For the sampler (any context). */
uint32_t krl_guest_pc(int *which);
/* ms per category since the last call (and the wall time), then reset; buf gets "name=ms ..." */
void krl_report(char *buf, unsigned size, double *wall_ms);
void krl_window_start(void);

/* what the emulation thread does now, for the profiler's sampler (krprof.h): category + 1 of the innermost KRL_TIME
   (or an explicit site), and of the innermost top-level category (< KRL_SH2_M: the parts of wall time); 0 outside */
extern volatile uint8_t krl_phase, krl_phase_outer;
const char *krl_name(int i);	/* the category / counter names of the LEDGER lines */
const char *krl_cname(int i);

/* a counter of the ledger, counted whether the ledger is on or not (the event counters report some of them too) */
#if KR_MEASURE
#define KRL_TALLY(c, n) (krl_cnt[c] += (n))
#else
#define KRL_TALLY(c, n) ((void)0)
#endif

#if KR_MEASURE
#define KRL_TIME(cat, stmt) \
	do { \
		if (krl_on) { \
			const uint8_t krl_ph_ = krl_phase, krl_po_ = krl_phase_outer; \
			uint64_t krl_t0_ = krl_now(); \
			krl_phase = (uint8_t)((cat) + 1); \
			if ((cat) < KRL_SH2_M) \
				krl_phase_outer = (uint8_t)((cat) + 1); \
			stmt; \
			krl_phase = krl_ph_; \
			krl_phase_outer = krl_po_; \
			krl_acc[cat] += krl_now() - krl_t0_; \
		} else { \
			stmt; \
		} \
	} while (0)
/* an explicit phase (the quantum's parts, the deciline's VDP part) */
#define KRL_PHASE(cat) do { if (krl_on) { krl_phase = (uint8_t)((cat) + 1); \
	if ((cat) < KRL_SH2_M) krl_phase_outer = (uint8_t)((cat) + 1); } } while (0)
#else
#define KRL_TIME(cat, stmt) do { stmt; } while (0)
#define KRL_PHASE(cat) ((void)0)
#endif
#endif
