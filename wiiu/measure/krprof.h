/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* Guest profiler (bench prof=1): where core 1's time
 * goes, by SH-2 block, by SH-2 instruction kind and generated-code part, by C function called from generated code,
 * by dispatcher exit cause, by SCU DSP program. Measures only; off by default (krprof_on = 0: one branch per site,
 * the generated code is the same word for word as without this file).
 *
 * Parts:
 *   code map      per word of the code area: SH-2 instruction kind, its index in the block, the generator part
 *                 (KRPPC_TAG_*); per block (records in code-area order): host range -> SH-2 start PC | CPU
 *   gen code      with krprof_on at compile time: every block starts with a store of its word index (krprof_blk,
 *                 the marker), every way out of generated code first stores its site and cause (krprof_exit)
 *   sampler       krprof_sample, from the PC sampler's alarm on core 1 (wiiu/bench/bench_prof.c): the interrupted
 *                 PC -> block / instruction / part, or the C chain up to generated code; the ledger phase
 *                 (krl_phase, krl_phase_outer); the running SH-2 and its PC
 *   exact counts  dispatcher exits by cause and site; quanta spent whole in a busy-wait loop (per loop) and the
 *                 samples taken in them; poll addresses of each busy-wait loop; SCU DSP calls, time, steps, idle
 *                 turns per DSP program (hash of program RAM)
 *   dump          krprof_dump: "PROF ..." lines to <bench dir>/prof_<label>.txt */
#ifndef KRPROF_H
#define KRPROF_H
#include <stdint.h>
#include <stdio.h>

#if KR_MEASURE
extern int krprof_on;
#else
#define krprof_on 0	/* KR_MEASURE=0 (wiiu/kronos.mk): not built in, what it guards drops out */
#endif
extern volatile uint32_t krprof_exit;	/* generated code: (word index of the exit site) | cause << 24 */
extern volatile uint32_t krprof_blk;	/* generated code: word index of the block entered last */
extern volatile uint32_t krprof_in_gen;	/* krppc_run: generated code (and the C it calls) is running */
extern volatile uint32_t krprof_gen_sp;	/* generated code: r1 of its frame (the entry stub stores it with krprof_on) */
/* guest instructions per CPU (0 master, 1 slave): every block compiled with krprof_on adds its instruction
   count at its entry (linked entries too); krprof_exit_note takes back the instructions a mid-block exit skipped */
extern volatile uint32_t krprof_gi[2];

/* exit causes (generated code stores them; 0: no site, a block compiled without the profile) */
enum {
	KRX_NONE, KRX_TEST,	/* the loop test failed inside or at the end of a block (cycles >= target) */
	KRX_PCHG,		/* after an instruction run by its handler: it did not step PC to the next instruction */
	KRX_DEAD,		/* after an instruction run by its handler: the block was discarded */
	KRX_HTEST,		/* after an instruction run by its handler: the loop test failed */
	KRX_LINK,		/* a direct jump not linked yet (C links it) */
	KRX_DELAY,		/* a delay slot run in C (fetch on a clear bus flag, or the word changed), then out */
	KRX_RTSTAIL,		/* rts with an interrupt return pending: its tail in C, then out */
	KRX_DYN,		/* jump through a register (jmp jsr rts braf bsrf): back to the dispatcher for the lookup */
	KRX_LASTH,		/* the block's last instruction is run by its handler (rte trapa sleep ldc-sr ...) */
	KRX_N
};

/* code map (krppc.c; the area: krppc_host_wiiu.c / krppc_host_sim.c): area, its reset, a compiled block's words (owner = SH-2 start PC | CPU, meta per word =
   kind | tag << 8 | instruction index << 11), the stubs' word ranges */
void krprof_map_area(uint32_t base, uint32_t words, uint32_t stub_words);
void krprof_map_reset(void);
void krprof_map_add(uint32_t org, uint32_t n, uint32_t owner, const uint16_t *meta, uint32_t ninsn);	/* ninsn: SH-2 instructions */
enum { KRPS_RUN, KRPS_EXIT, KRPS_CALL, KRPS_MEM, KRPS_END, KRPS_N };	/* stub ranges [KRPS_x, KRPS_x+1) */
void krprof_map_stubs(const uint32_t *starts);

/* dispatcher (krblk.c) */
void krprof_q_begin(void);
void krprof_q_end(uint32_t loop_key, int whole, uint32_t cycles);
void krprof_exit_note(int cpu, uint32_t pend, int slice_end);
/* a busy-wait loop (blk_is_idle) seen for the first time: its poll addresses at that entry; dt / count-loop flags */
int krprof_loop_known(uint32_t key);
void krprof_loop_note(uint32_t key, int n, const uint32_t *addr, int naddr, uint32_t flags);

/* SCU DSP (scu.c): kr_dsp_pdirty is set by every write into program RAM */
extern int kr_dsp_pdirty;
void krprof_dsp(const uint32_t *pram, uint32_t pc0, uint32_t steps_in, uint32_t idle_turns, uint64_t ticks);

/* sampler (bench_prof.c, alarm on core 1): pc / lr / r1 of the interrupted context; [stk_lo, stk_hi) the
   emulation thread's stack; ctx_emu: the context is the emulation thread's */
void krprof_sample(uint32_t pc, uint32_t lr, uint32_t sp, uint32_t stk_lo, uint32_t stk_hi, int ctx_emu);
void krprof_begin(int hz);	/* window start: tables cleared, ledger snapshot */
void krprof_end(void);		/* window end */
void krprof_ledger_fold(int counters);	/* krledger.c: before krl_report (0) / krl_report2 (1) reset their sums */
/* the PROF lines of the window to f; summary lines (a few) through line() */
void krprof_dump(FILE *f, const char *label, int frames, void (*line)(const char *));
#endif
