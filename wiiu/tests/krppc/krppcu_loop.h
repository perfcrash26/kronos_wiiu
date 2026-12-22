/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* krppcu_loop: whole-slice differential runs through the dispatcher (U5b, U6, U7; README.md). One or both SH-2s run
 * slices of a program from the same memory image and contexts, twice:
 *   JIT     the core's Exec (krblk_exec on core 12: block lookup and build, compile, links, flushes, discards), the
 *           write-notify filter on, as the emulator runs it
 *   interp  Kronos's interpreter (SH2Core = &SH2KronosInterpreter: its Init, Exec, write notify), the filter off
 * both from fresh tables (every entry decode); then both contexts (whole SH2_struct but `instruction`), both Work
 * RAMs, the open rows and the test device must be equal. A hook between slices (the same on both runs) can write
 * memory from outside (another thread too), empty the code area or flush the block cache on the JIT run. */
#ifndef KRPPCU_LOOP_H
#define KRPPCU_LOOP_H

#include "krppcu.h"

//////////////////////////////////////////////////////////////////////////////
// a small SH-2 assembler: words, labels, branches resolved by kla_end

#define KLA_MAX 4096
typedef struct {
	u32 base;		/* address of w[0] (High / Low Work RAM or BIOS, any mirror) */
	int n;
	u16 w[KLA_MAX];
	int lab[256];		/* word index of each label, -1 not placed */
	int nfix;
	struct { int at, lab; } fix[256];
} kla;
void kla_init(kla *a, u32 base);
int kla_w(kla *a, u16 w);		/* appends w, returns its index */
void kla_org(kla *a, u32 addr);		/* nops up to addr */
void kla_label(kla *a, int id);
void kla_br(kla *a, u16 op, int id);	/* op: SH_BRA, SH_BSR (12-bit) or SH_BT, SH_BF, SH_BTS, SH_BFS (8-bit) to label id */
u32 kla_at(const kla *a, int id);	/* the address of label id */
int kla_end(kla *a);			/* resolves the branches: 0, or -1 (a label missing, out of range) */
void kla_put(const kla *a);		/* the words into memory (no write notify: before a run only) */

#define SH_NOP 0x0009u
#define SH_RTS 0x000Bu
#define SH_SELF 0xAFFEu			/* bra . (SH2InfiniteLoop: the rest of the slice) */
#define SH_BRA 0xA000u
#define SH_BSR 0xB000u
#define SH_BT 0x8900u
#define SH_BF 0x8B00u
#define SH_BTS 0x8D00u
#define SH_BFS 0x8F00u
#define SH_RN(op, n) ((u16)((op) | ((n) & 15) << 8))
#define SH_RMN(op, m, n) ((u16)((op) | ((n) & 15) << 8 | ((m) & 15) << 4))
#define SH_MOVI(i, n) SH_RN(0xE000u | ((i) & 0xFF), n)	/* mov #i,Rn */
#define SH_ADDI(i, n) SH_RN(0x7000u | ((i) & 0xFF), n)	/* add #i,Rn */
#define SH_ADD(m, n) SH_RMN(0x300Cu, m, n)
#define SH_MOV(m, n) SH_RMN(0x6003u, m, n)
#define SH_MOVBS(m, n) SH_RMN(0x2000u, m, n)		/* mov.b Rm,@Rn */
#define SH_MOVWS(m, n) SH_RMN(0x2001u, m, n)
#define SH_MOVLS(m, n) SH_RMN(0x2002u, m, n)
#define SH_MOVBL(m, n) SH_RMN(0x6000u, m, n)		/* mov.b @Rm,Rn */
#define SH_MOVWL(m, n) SH_RMN(0x6001u, m, n)
#define SH_MOVLL(m, n) SH_RMN(0x6002u, m, n)
#define SH_DT(n) SH_RN(0x4010u, n)
#define SH_JMP(m) SH_RN(0x402Bu, m)
#define SH_JSR(m) SH_RN(0x400Bu, m)
#define SH_XOR(m, n) SH_RMN(0x200Au, m, n)

//////////////////////////////////////////////////////////////////////////////
// the test device: page 0x100 of the address map (0x21000000 cache-through, 0x01000000 cached), unused on the
// Saturn, so both cores reach it only through C. Long stores to its registers:

#define KL_DEV 0x21000000u
#define KL_DEV_LATCH 0x00u	/* the address of the next DMA write */
#define KL_DEV_DMAW 0x04u	/* DMAMappedMemoryWriteWord(latch, low 16 bits): both CPUs notified; latch += 2 */
#define KL_DEV_DMAL 0x08u	/* the same, 32 bits; latch += 4 */
#define KL_DEV_ABUS 0x0Cu	/* clears the writer's bus flag (SH2UpdateABusAccess(0), as SCU DMA end does) */
#define KL_DEV_IRL 0x10u	/* SH2IntcSetIrl(the writer, level = value & 15): an interrupt raised by this store */
#define KL_DEV_IRLO 0x14u	/* the same on the other CPU */
#define KL_DEV_NMI 0x18u	/* SH2IntcSetNmi(the writer) */
#define KL_DEV_LOG 0x1Cu	/* appends (the value, the writer's cycles, its CPU) to the log */
#define KL_DEV_CUT 0x20u	/* kr_cut(the writer, KR_CUT_REG, value): its slice ends value cycles later, as a span scheduler cut */
extern u32 kl_cuts;		/* stores to KL_DEV_CUT that ended a slice earlier */
#define KL_DEV_RIRL 0x40u	/* loads of 0x40 + 4 * level: SH2IntcSetIrl(the reader, level) (level 0: nothing) */
/* loads of any size return the load counter (then + 1); other stores are kept in `last`; every access by an SH-2
   records its regs.PC and cycles at the call (generated code must have stored both before it calls C) */
typedef struct { u32 latch, loads, last, at_pc, at_cycles, nlog, loghash; } kl_dev;
extern kl_dev kl_device;
/* the log (its first KL_LOG entries; nlog and loghash cover all), of the run on core KRPPCU_JIT / KRPPCU_INTERP:
   the runners (kl_diff, krg_diff) set kl_log_core */
#define KL_LOG 2048
typedef struct { u32 v, cycles, cpu; } kl_logent;
extern kl_logent kl_log[2][KL_LOG];
extern int kl_log_core;
int kl_dev_active(void);
/* the first entry where the logs of the two runs differ, n entries each: 1 and a text, 0 equal */
int kl_log_cmp(u32 njit, u32 nint, char *d, unsigned size);
void kl_dev_on(void);		/* installs the handlers (the case's start), state zero */
void kl_dev_off(void);		/* puts back the unhandled-area handlers */

//////////////////////////////////////////////////////////////////////////////
// runs

#define KL_SLICES 256
typedef struct kl_run {
	SH2_struct m, s;	/* the contexts at the start (s with two) */
	int two;		/* the slave runs too: each slice is master then slave */
	int full;		/* a slice is SH2Exec (the core, then FRTExec, WDTExec and DMAProc, as yabause.c runs it), not the core alone */
	int slices;
	u32 q[KL_SLICES];	/* the budget of each slice */
	/* after every slice (core KRPPCU_JIT or KRPPCU_INTERP; the same outside effects on both) */
	void (*between)(struct kl_run *run, int core, int slice);
	void *arg;
	/* after the JIT run: its counters (krppc_stats, krblk_stats; KRPPC_ST_ENTERS ..) */
	u64 jit[16];
	u32 blk[8];
} kl_run;

/* the current Work RAMs, open rows and device state are the start of every run from now on */
void kl_image(void);
/* both runs; 0 equal, else 1 and a krppcu_fail "what <first difference>" */
int kl_diff(struct krppcu_res *r, kl_run *run, const char *what);
/* the jump cache (krppc.h krppc_jc): every entry that is not clear leads to the code of the live block of its PC on that
   CPU; 0, or 1 and a text. kl_diff checks it after every slice of the JIT run, krg_diff after the run */
int kl_jc_audit(char *d, unsigned size);
/* a further check after every slice of the JIT run, with kl_jc_audit (NULL: none; a case sets it and clears it): 0, or 1
   and a text */
extern int (*kl_slice_audit)(char *d, unsigned size);
/* run counters in one place: blocks_compiled, links, unlinks, flushes, discards over every kl_diff since kl_tally_reset */
typedef struct { u64 runs, compiled, links, unlinks, ccfull, flushes, discarded, deferred, mismatch; } kl_tally;
extern kl_tally kl_sum;
void kl_tally_reset(void);
void kl_tally_note(struct krppcu_res *r);	/* adds the sums to the case's note */
/* random budgets: 1-8, 9-64 or 100-999 cycles */
void kl_quanta(kl_run *run, krppcu_rng *g, int slices);
/* the contexts at the start: MSH2 / SSH2 as they are, PC, R15 in the stack window, SR 0xF0, cycles 0 */
void kl_start(kl_run *run, u32 pc_m, u32 pc_s);
/* 1 when krppc_link patches jumps in this build (KRPPC_LINK; the nolink runner is built with 0) */
int kl_linking(void);
/* run fn(arg) on another thread and wait for it. On the Wii U that thread is put on a core other than the codegen
   core: krppc tells "another thread" by the core (krppc_host_wiiu.c other_thread) */
void kl_other_thread(void *(*fn)(void *), void *arg);
/* the block pool of krblk.c with n blocks (krblk_pool_blocks; the tables and the pool made again) */
void kl_pool(unsigned n);
/* krppc's code area: words used and its size (the next compile with used + 8192 > size returns "full") */
extern u32 krppc_cc_used, krppc_cc_words;
#define KL_BUF_WORDS 8192u	/* krppc_int.h BUF_WORDS */
void krblk_flush_all(void);
extern unsigned krblk_pool_blocks;
extern int krblk_pool_reuse, krblk_pool_evict;

#endif
