/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* krppcu_gen: random SH-2 programs for the krppc tests (H4 fuzzer, U3 blocks, U4 timing, H9 system; README.md).
 *
 * A program is a list of ops (instruction words with symbolic labels) that the assembler lays out from an origin in
 * High Work RAM, Low Work RAM or the BIOS ROM. Ops come in groups: a group is removed whole when a failing program is
 * shrunk (a loop's counter set, test and branch; a call with its address set-up and delay slot), so every subset of
 * the groups is a valid program again. Generated programs keep to these registers:
 *   R0-R7   data (the only destinations of ALU ops and loads)
 *   R8 R9   High / Low Work RAM data bases (KRPPCU_DATA_MID in a mirror), R10 a third base (GBR's value)
 *   R11 R12 pointers, set from a base at the start of each group that uses them (post-increment, pre-decrement, mac)
 *   R13 R14 loop counters (outer, inner)   R15 the stack (High Work RAM, top of the data window)
 * so every access stays in the data windows of krppcu_mem (the stack and the trapa / interrupt vector table too).
 * Subroutines and exception handlers have no loops (the counters stay the caller's) and keep the stack balanced.
 * Self-modifying stores are a knob (smc, off: U6 is its own case set).
 *
 * Knob anyreg (C0.6): no register is a fixed base. Any of R0-R14 is an ALU / load destination, R15 too in main
 * (below); every access through a register is preceded, in its group, by a mask of that register into a data window:
 *   stc GBR,Rt; extu.b Rb,Rb; shll2 Rb (shll / none for 16 / 8 bits); add Rt,Rb     (Rt, Rb any free registers)
 * so the address is GBR + 0..0x3FC from Rb's own (data-dependent) value. GBR is always a window centre
 * (KRPPCU_DATA_MID of High / Low Work RAM, any mirror): it changes only through a rebase group (mov / shll8 / add /
 * shll16 into a free register, ldc Rt,GBR). @(R0,Rb) masks R0 too (and #0xFC,R0). The stack: R15 is a destination
 * only in main, only in programs without asynchronous interrupts (knob irq off), and every such write is followed in
 * its group by mov R15,Rx (the value is used) and R15 rebuilt as the stack top (mov / shll8 / add on R15 alone); push /
 * pop pairs, calls and trapa are their own groups, so R15 is the stack top whenever the stack is used. Loop counters:
 * two registers per program drawn from R1-R14 when the program may have loops (no other piece writes them). The irq
 * handler saves R0-R14, MACH and MACL. */
#ifndef KRPPCU_GEN_H
#define KRPPCU_GEN_H

#include "krppcu.h"

#define KRG_MAX_OPS 4096
#define KRG_MAX_LABELS 768
#define KRG_MAX_WORDS 3072
#define KRG_STACK_TOP 0x060F0F00u	/* R15 at entry (High Work RAM, in the data window) */
#define KRG_VBR 0x060EF000u		/* the vector table (data window, below every store) */
#define KRG_TRAPA0 0x20			/* trapa #KRG_TRAPA0 + k: handler k */
#define KRG_IRQ_VEC 0x40		/* IRL interrupts (ICR = 0): vector 0x40 + level / 2; knob irq gives 0x40-0x47 a handler */

enum { KRG_INSN, KRG_LABEL };
/* fixups: the word takes a field from a label's address when the program is assembled */
enum { FX_NONE, FX_D8, FX_D12, FX_ABS3, FX_ABS2, FX_ABS1, FX_ABS0, FX_RELH, FX_RELL };

typedef struct {
	u16 w;		/* the word, the fixed-up field 0 */
	u8 type;	/* KRG_INSN, KRG_LABEL */
	u8 fix;		/* FX_* */
	u8 slot;	/* a delay slot: shrink makes it a nop (removing it would pull the next word in) */
	u8 fixed;	/* structure (the end of main, returns): removed only with its whole subroutine or handler */
	u8 region;	/* 0 main, 1 + i subroutine i, 32 + h handler h, 48 the interrupt handler */
	s16 lab;	/* KRG_LABEL: its id; a fixup: the target label */
	s16 anchor;	/* FX_REL*: the label at the braf / bsrf (the offset is from its address + 4) */
	u32 aux;	/* FX_ABS*: xor on the address (another mirror of the same code) */
	u32 grp;	/* ops of one group are removed together */
} krg_op;

/* knobs (krg_default: the H4 mix) */
typedef struct {
	int max_ops;		/* main's size limit (ops) */
	int subs;		/* subroutines (bsr / jsr / bsrf), up to this many */
	int loops, calls, branches, memory, macdiv, srops, literals;	/* weights of those pieces (0: none) */
	int trapa;		/* trapa with handlers (rte) */
	int illegal;		/* undecoded words (the illegal-instruction exception, vector 4) */
	int mirrors;		/* jmp / jsr targets through the other mirror (0x2... / 0x0...) now and then */
	int smc;		/* self-modifying stores into the program ahead (off by default: U6) */
	int code_area;		/* -1 random, else KRBLK_AREA_* for the origin */
	int straight;		/* 1: one straight run of singles and groups, no control flow (U3 / U4 blocks) */
	int irq;		/* an interrupt handler (rte) for the IRL vectors 0x40-0x47 */
	int ic;			/* input-capture writes (H9): bit 0 to SINIT (0x01000000, the slave's FRT), bit 1 to MINIT */
	int frt;		/* FRT register reads and writes (0xFFFFFE11-0xFFFFFE17: FTCSR, FRC, OCRA, TCR) */
	/* C0.6 (above, and README): */
	int anyreg;		/* any register a destination; every access masked into a data window */
	int pressure;		/* weight: straight runs that write and read every free GPR, GBR, MACH, MACL (PR in main) */
	int tpairs;		/* weight: T producer / consumer pairs across a C call, a block end, a fallback, SR moves, trapa */
	int fallbacks;		/* weight: fallback instructions (addv subv cmp/str tas and/or/xor/tst.b @(R0,GBR)) */
	int devirq;		/* weight (H14; needs anyreg, irq and kl_dev_on): the test device raises an interrupt mid-block */
	u32 org;		/* the origin (0: random in the area's code region) */
	u32 vbr, stack;		/* the vector table and the stack top (0: KRG_VBR, KRG_STACK_TOP; a second CPU needs its own) */
} krg_knobs;
void krg_default(krg_knobs *k);

typedef struct {
	krg_op op[KRG_MAX_OPS];
	int nop;
	int nlab;
	u32 lab_addr[KRG_MAX_LABELS];
	u32 org;		/* the address of the first word (mirror bits included) */
	u16 w[KRG_MAX_WORDS];	/* assembled */
	int nw;
	u32 main_end;		/* address of main's "bra ." */
	u32 vbr, stack;		/* the vector table krg_load fills, R15 at entry */
	int nvec;
	u8 vec[16];		/* vector numbers ... */
	s16 vec_lab[16];	/* ... and the label of their handler */
	u32 seed;		/* the generator seed (a repro) */
	int anyreg;		/* made with knob anyreg: krg_state draws R8-R12 too (no fixed bases) */
} krg_prog;

/* a random program (assembled; 0, or -1 when no layout fitted after retries) */
int krg_generate(krg_prog *p, uint32_t seed, const krg_knobs *k);
/* lay the ops out from p->org, resolve labels: 0, -1 when a displacement is out of range or the program too long */
int krg_assemble(krg_prog *p);
/* the words into memory and the vector table entries into the data window (call after krppcu_mem_fill) */
void krg_load(const krg_prog *p);
/* bytes of the program's code (for the table resets) */
static inline u32 krg_bytes(const krg_prog *p) { return 2u * (u32)p->nw; }

/* the starting context of a program run: registers random / edge, the bases, the stack, GBR and VBR, the bus flag,
   SR (I bits from imask), the budget */
void krg_state(SH2_struct *c, krppcu_rng *g, const krg_prog *p, unsigned budget);
/* a budget from the mix: short (budget exits inside the first blocks), medium, long (the program ends in bra .) */
unsigned krg_budget(krppcu_rng *g);
/* random page tags of the data windows (stores through C now and then), the open rows */
void krg_tags(krppcu_rng *g);

/* print a program (hex + disassembly) and the state it starts from, as krppcu_log lines with a prefix */
void krg_print(const krg_prog *p, const SH2_struct *s, const char *tag);
/* groups of the program (shrink): whole subroutines and handlers first (KRG_REGION | region), then the ids in use in
   program order */
#define KRG_REGION 0x80000000u
int krg_groups(const krg_prog *p, u32 *ids, int max);
/* a copy of p without group id (a delay slot group becomes a nop): 0, or -1 when it does not assemble or the group
   was a nop slot already */
int krg_without(krg_prog *dst, const krg_prog *src, u32 grp);

/* ---- hand-made programs (U3, U4, H9): each word its own group ---- */
void krg_begin(krg_prog *p, u32 org);		/* an empty program at org (vectors: none; vbr / stack default) */
void krg_word(krg_prog *p, u16 w);
int krg_label(krg_prog *p);			/* a new label (place it with krg_place) */
void krg_place(krg_prog *p, int l);
void krg_ref(krg_prog *p, u16 w, int fix, int l);	/* a word with a fixup to label l (FX_D8, FX_D12) */
void krg_addr_r0(krg_prog *p, int l, u32 aux);	/* R0 = the address of label l (xor aux): 7 words */
void krg_vector(krg_prog *p, int vec, int l);
int krg_finish(krg_prog *p);			/* main's end (bra .; nop) is not added: 0 when it assembles */
/* a random single instruction (ALU, or with mem a load / store through R8-R10 / GBR): any may sit in a delay slot */
u16 krg_single(krppcu_rng *g, int mem);

/* ---- runs (krppcu_gen.c) ---- */
/* the interpreter (core/sh2/sh2_kronos/src/sh2int.c), the reference for the dispatcher runs */
void SH2KronosInterpreterExec(SH2_struct *context, u32 cycles);
/* Put the interpreter's table entries of [pc, pc + bytes) of both CPUs back to decode (warm 0), discarding the blocks
   that hold them (krblk_touch), or to the handler of the word in memory (warm 1: as after a first run). Both runs of a
   dispatcher compare start from the same tables: a decode entry fetches the word again (bus flag, open row cycles). */
void krg_tables(u32 pc, u32 bytes, int warm);


/* ---- one test vector: two runs and a compare ---- */
#define KRG_MAX_SLICES 16
typedef struct {
	krg_prog *p;
	SH2_struct S;		/* the starting context (PC = p->org) */
	krppcu_mem pre0;	/* the data windows and rows before krg_load (which adds the vector table) */
	/* 0: krppcu_exec_blocks, one block at a time, compiled fresh, against the handlers (no block cache);
	   1: the core's dispatcher (SH2Core->Exec: block cache, links, count loops, table hooks) against the
	   interpreter (SH2KronosInterpreterExec), slice by slice */
	int disp;
	int warm;		/* dispatcher: the tables of the program start warm (handlers) or cold (decode) */
	int nslices;
	u32 slice[KRG_MAX_SLICES];	/* dispatcher: the budget of each slice */
	u8 irl[KRG_MAX_SLICES];		/* dispatcher: after slice i, SH2IntcSetIrl(irl[i]) when not 0 */
	void (*after)(SH2_struct *c, int slice, void *arg);	/* dispatcher: after each slice, on both runs */
	void *arg;
} krg_vec;
typedef struct {
	SH2_struct c;
	krppcu_mem m;
} krg_snap;
/* one run (KRPPCU_JIT / KRPPCU_INTERP): memory from pre0 and the program, then the blocks or the slices; out gets a
   snapshot at the end (blocks) or after each slice. Returns the snapshots, -1 when the run failed. */
int krg_run(const krg_vec *v, int core, krg_snap *out);
/* a vector for program p: the base context of MSH2 or SSH2, random data windows, page tags, rows, krg_state with a
   krg_budget budget; dispatcher: tables cold or warm, 1-6 slices (short ones often) */
void krg_vec_init(krg_vec *v, krg_prog *p, krppcu_rng *g, int disp, int slave);
/* both runs and the compare (contexts, data windows and rows; dispatcher: also the program's table entries after the
   last slice): 0 equal, 1 + the index of the first differing snapshot (d: what differs), -1 a run failed */
int krg_diff(const krg_vec *v, char *d, unsigned size);
/* every run's blocks (exec_blocks mode) / slices, for the notes */
extern u64 krg_blocks_run, krg_slices_run;
/* anyreg generation counts: destinations drawn per register (R15: writes followed by the stack rebuild), T pairs,
   pressure runs */
extern u64 krg_dst[16], krg_pairs, krg_pressure;
/* knob devirq: handler entries logged to the test device by the JIT runs of krg_diff */
extern u64 krg_irqs;

#endif
