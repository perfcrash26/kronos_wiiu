/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Emulation-thread time ledger, see krledger.h */
#include <stdio.h>
#include <string.h>
#include "krledger.h"
#include "sh2core.h"
#include "krprof.h"
#include "krprobe.h"
#include "scu.h"
#include "yabause.h"

int krl_on, krl_samp;
uint64_t krl_acc[KRL_N];
uint64_t krl_cnt[KRL_C_N];
volatile const void *krl_cur_sh2;
volatile uint64_t krl_scsp_work_last;
volatile uint8_t krl_phase, krl_phase_outer;
static uint64_t krl_window;
static uint64_t frame_t0, first_access;	/* first_access: ticks after frame_t0, 0 = none yet */

void krl_frame_begin(void)
{
	if (!krl_on)
		return;
	frame_t0 = krl_now();
	first_access = 0;
	if (!(ScuRegs->IMS & 0x40))
		krl_cnt[KRL_C_SNDREQ_OPEN_FRAMES]++;	/* frames that start with the SCU's sound request unmasked */
}

/* the deciline loop (yabause.c): its VDP events from krl_deciline_begin to krl_cpus_begin, its CPUs to
   krl_cpus_end (less the waits for the sound frame in between: not SH-2 time) */
static uint64_t dl_events_t0, dl_cpus_t0, dl_wait0;

void krl_deciline_begin(void)
{
	dl_events_t0 = krl_now();
}

void krl_cpus_begin(void)
{
	dl_cpus_t0 = krl_now();
	dl_wait0 = krl_acc[KRL_SCSP_WAIT];
	krl_acc[KRL_VDP_EVENTS] += dl_cpus_t0 - dl_events_t0;
}

void krl_cpus_end(void)
{
	krl_acc[KRL_SH2] += krl_now() - dl_cpus_t0 - (krl_acc[KRL_SCSP_WAIT] - dl_wait0);
}

/* one lockstep step: the event counters' clock, and one step in 16 timed by parts (KRL_LP_*) */
int krl_lockstep_step(void (*exec)(struct SH2_struct_s *sh, int cycles), int n)
{
	static uint32_t lp_n;
	uint64_t t0, t1, t2;
	if (krp_on)
		krp_slice((uint32_t)n);
	if (!krl_on)
		return 0;
	krl_samp = (lp_n++ & 15) == 0;
	if (!krl_samp)
		return 0;
	t0 = krl_now();
	exec(MSH2, n);
	t1 = krl_now();
	if (yabsys.IsSSH2Running)
		exec(SSH2, n);
	t2 = krl_now();
	ScuExec(n);
	krl_samp = 0;
	krl_acc[KRL_LP_M] += (t1 - t0) * 16;
	krl_acc[KRL_LP_S] += (t2 - t1) * 16;
	krl_acc[KRL_LP_SCU] += (krl_now() - t2) * 16;
	return 1;
}

void krl_snd_access(void)
{
	if (!krl_on)
		return;
	krl_cnt[KRL_C_SND_ACCESS]++;
	if (!first_access && frame_t0) {
		first_access = krl_now() - frame_t0;
		if (!first_access)
			first_access = 1;
		krl_cnt[KRL_C_SND_FRAMES_TOUCHED]++;
	}
}

/* projected wait under "wait at the first sound access": the sound frame starts with the CPU's frame and takes
   krl_scsp_work_last; the CPU would wait at its first access (or at the next frame's start if none) for the rest */
void krl_frame_end(void)
{
	uint64_t len, at, work;
	if (!krl_on || !frame_t0)
		return;
	len = krl_now() - frame_t0;
	at = first_access ? first_access : len;
	work = krl_scsp_work_last;
	if (work > at)
		krl_acc[KRL_SCSP_PROJ] += work - at;
	krl_cnt[KRL_C_FRAMES]++;
	frame_t0 = 0;
}

static const char *const tname[] = { "sh2_m", "sh2_s", "idle_m", "idle_s", "scu_dsp", "scsp_work", "scsp_proj",
	"lp_m", "lp_s", "lp_scu", "lp_core", "lp_onchip", "jit_commit", "jit_compile", "jit_flush", "sl_int", "sl_gen",
	"sl_tbl", "ev_setup", "ev_line1", "ev_line2", "ev_lineo", "ev_vbl", "v1_walk", "v1_rec", "scu_int", "scu_dma",
	"scu_tmr", "notify" };
static const char *const cname[KRL_C_N] = { "slices_m", "slices_s", "idle_slices_m", "idle_slices_s", "cyc_m",
	"cyc_s", "idle_cyc_m", "idle_cyc_s", "notify_calls", "notify_hw", "notify_hits", "snd_access",
	"snd_frames_touched", "snd_req", "snd_req_unmasked", "cdda_bytes", "dsp_calls", "frames", "sndreq_open_frames",
	"dsp_idle_turns", "ovl_frames", "ovl_midsync", "cdda_staged",
	"commits", "commit_words", "compiles", "disc_touch", "disc_mirror",
	"disc_other", "flush_pool", "flush_cc", "flush_other", "live_at_flush", "pool_sweeps", "pool_reused", "gen_runs",
	"exit_unlinked", "exit_slice", "exit_other", "notify_skipped", "dma_fast", "dma_slow", "pool_evicts", "pool_evicted",
	"onchip_rd", "loop_runs", "loop_iters", "quanta", "cut_ic", "cut_reg", "cut_watch", "q32_dma", "q32_hot",
	"sleeps" };
static const char *const name0[KRL_SH2_M] = { "sh2_scu", "vdp_events", "smpc", "cd", "scsp_wait", "emu_total",
					  "front_audio", "front_video" };

const char *krl_name(int i)
{
	return i < KRL_SH2_M ? name0[i] : i < KRL_N ? tname[i - KRL_SH2_M] : "?";
}

const char *krl_cname(int i)
{
	return i < KRL_C_N ? cname[i] : "?";
}

void krl_report2(char *buf, unsigned size)
{
	double k = 1.0 / (double)krl_ticks_per_ms();
	unsigned len = 0, i;
	buf[0] = 0;
	for (i = KRL_SH2_M; i < KRL_N && len < size; i++)
		len += snprintf(buf + len, size - len, "%s%s=%.1f", len ? " " : "", tname[i - KRL_SH2_M], (double)krl_acc[i] * k);
	for (i = 0; i < KRL_C_N && len < size; i++)
		len += snprintf(buf + len, size - len, " %s=%llu", cname[i], (unsigned long long)krl_cnt[i]);
	krprof_ledger_fold(1);	/* profiler: the profile window's sums */
	memset(krl_cnt, 0, sizeof(krl_cnt));
}

#ifdef __wiiu__
#include <coreinit/time.h>
uint64_t krl_now(void)	/* the timebase (62.15 MHz on the console); OSGetSystemTime rather than mftb: Cemu's mftb ran
			   backwards between reads (garbage windows), its OSGetSystemTime does not */
{
	return (uint64_t)OSGetSystemTime();
}
uint64_t krl_ticks_per_ms(void)
{
	return 62156;	/* 248.625 MHz bus / 4 */
}
#else
#include <time.h>
uint64_t krl_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}
uint64_t krl_ticks_per_ms(void)
{
	return 1000000;
}
#endif

uint32_t krl_guest_pc(int *which)
{
	const SH2_struct *sh = (const SH2_struct *)krl_cur_sh2;
	if (!sh) {
		*which = 0;
		return 0;
	}
	*which = sh == MSH2 ? 1 : 2;
	return sh->regs.PC;
}

/* bench cpuevery=<n>: both SH-2s and the CD block between frames (hang hunting) */
#include "cs2.h"
void krl_cpu_line(char *buf, unsigned size)
{
	snprintf(buf, size, "m_pc=%08x m_pr=%08x m_sr=%03x s_pc=%08x s_pr=%08x s_sr=%03x cd_hirq=%04x cd_mask=%04x "
		 "cd_status=%02x cd_fad=%06x cr=%04x %04x %04x %04x",
		 (unsigned)MSH2->regs.PC, (unsigned)MSH2->regs.PR, (unsigned)(MSH2->regs.SR.all & 0x3ff),
		 (unsigned)SSH2->regs.PC, (unsigned)SSH2->regs.PR, (unsigned)(SSH2->regs.SR.all & 0x3ff),
		 Cs2Area ? Cs2Area->reg.HIRQ : 0, Cs2Area ? Cs2Area->reg.HIRQMASK : 0, Cs2Area ? Cs2Area->status : 0,
		 Cs2Area ? (unsigned)Cs2Area->FAD : 0, Cs2Area ? Cs2Area->reg.CR1 : 0, Cs2Area ? Cs2Area->reg.CR2 : 0,
		 Cs2Area ? Cs2Area->reg.CR3 : 0, Cs2Area ? Cs2Area->reg.CR4 : 0);
}

void krl_window_start(void)
{
	memset(krl_acc, 0, sizeof(krl_acc));
	memset(krl_cnt, 0, sizeof(krl_cnt));
	krl_window = krl_now();
}

void krl_report(char *buf, unsigned size, double *wall_ms)
{
	uint64_t now = krl_now(), inner = 0;
	double k = 1.0 / (double)krl_ticks_per_ms();
	unsigned len = 0, i;
	*wall_ms = krl_window ? (double)(now - krl_window) * k : 0.0;
	buf[0] = 0;
	for (i = 0; i < KRL_SH2_M && len < size; i++) {
		len += snprintf(buf + len, size - len, "%s%s=%.1f", i ? " " : "", name0[i], (double)krl_acc[i] * k);
		if (i < KRL_EMU_TOTAL)
			inner += krl_acc[i];
	}
	if (len < size)
		snprintf(buf + len, size - len, " emu_other=%.1f outside_emu=%.1f",
			 (double)(krl_acc[KRL_EMU_TOTAL] - inner) * k, *wall_ms - (double)krl_acc[KRL_EMU_TOTAL] * k);
	krprof_ledger_fold(0);	/* profiler: the profile window's sums */
	memset(krl_acc, 0, sizeof(krl_acc));
	krl_window = now;
}

extern scudspregs_struct *ScuDsp;   /* scu.c */

void krl_scu_dsp_prof(void (*exec)(uint32_t), uint32_t n)
{
   const uint32_t pc = ScuDsp->PC;
   const uint64_t idle = krl_cnt[KRL_C_DSP_IDLE_TURNS], t = krl_now();
   KRL_TIME(KRL_SCU_DSP, exec(n));
   krprof_dsp(ScuDsp->ProgramRam, pc, n, (uint32_t)(krl_cnt[KRL_C_DSP_IDLE_TURNS] - idle), krl_now() - t);
}
