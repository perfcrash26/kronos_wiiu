/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* krppcu: unit tests of the SH-2 to PowerPC recompiler (wiiu/sh2_ppc, krppc) on x86 (README.md). Generated code runs
 * in the PowerPC simulator (krppc_sim.c); the reference is Kronos's interpreter (its per-word handlers). Cases are
 * listed in krppcu_cases.h, one file per area (case_*.c). */
#ifndef KRPPCU_H
#define KRPPCU_H

#include <stdint.h>
#include "core.h"
#include "sh2core.h"
#include "krblk.h"

/* registry flags (krppcu_cases.h) */
#define KRPPCU_SLOW 1u		/* long case: only with -a (all) or when named */

/* what a case reports (krppcu_run.c formats the line) */
struct krppcu_res {
	uint64_t n;		/* items compared (trials, tests, words) */
	uint64_t fails;		/* items that differ */
	char first[200];	/* the first failure, no spaces (a repro: word, trial, field, both values) */
	char note[400];		/* key=value pairs, no spaces inside values */
	const char *skip;	/* set: result skip */
	int bad;		/* setup failed: fail even with fails 0 */
};

struct krppcu_case {
	const char *id, *area;
	uint32_t seed;
	unsigned flags;
	void (*run)(struct krppcu_res *r, uint32_t seed);
};
extern const struct krppcu_case krppcu_cases[];
extern const unsigned krppcu_ncases;

/* ---- runner (krppcu_run.c) ---- */
extern unsigned krppcu_scale;	/* trials multiplier (-x N; 1 = the default sizes) */
extern unsigned krppcu_seeds;	/* seeds per case (-s N, default 3): seed, seed + 1, ... */
extern unsigned krppcu_div;	/* trials divisor of the running case (console profile; 1 = the default sizes) */
/* a case's trial count: base x scale / div, at least 1 (div 1: base x scale, the x86 sizes) */
static inline unsigned krppcu_n(unsigned base)
{
	const unsigned n = base * krppcu_scale / (krppcu_div ? krppcu_div : 1);
	return n ? n : 1;
}
/* 1: the console profile (krppcu_run.c): its case order when no list is given, and per case seeds and a trials
   divisor (the Wii U default; x86 -c) */
extern int krppcu_profile;
extern volatile unsigned krppcu_case_i, krppcu_case_n;	/* the running case: i of n (1-based), for a heartbeat */
/* what runs now (a case sets it before each trial): the x86 main prints it when the process crashes */
extern char krppcu_where[160];
/* bumped by every run of generated code or handlers and every output line: a console watchdog sees the test move */
extern volatile unsigned krppcu_progress;
/* every output line goes to the sink (x86: stdout; a console runner: UDP / SD) */
extern void (*krppcu_sink)(const char *line);
/* called before each case runs (a console runner logs it: the last case named before a crash) */
extern void (*krppcu_case_start)(const char *id);
/* only: ids separated by commas, run in that order (else the registry's order, or the profile's); all: also the
   KRPPCU_SLOW cases; returns failed cases */
int krppcu_run_all(const char *only, int all, const char *build);
void krppcu_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));	/* a "krppcu: ..." info line */
/* counts a failure, keeps the first description */
void krppcu_fail(struct krppcu_res *r, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void krppcu_note(struct krppcu_res *r, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* ---- F4L, the closed form of poll loops (case_f4l.c; design: wiiu/sh2_ppc/krppc_poll.c) ----
   The key and its counters come with the code (krppc.h / krppc.c), as these definitions:
     int krppc_poll_loops;     the key (bench key f4l=0|1): 1 = closed forms of poll loops on
     u32 krppc_poll_closed;    closed forms taken: back branches of a poll loop that added k >= 1 turns at once
     u32 krppc_poll_limited;   of them, those whose k the timer's next event cut short (FTCSR polls)
   Until then the weak references are NULL: the cases run their f4l=0 half (today's recompiler == the interpreter) and
   say "no F4L yet" for the other. Once they exist, f4l=1 runs fail when no closed form was taken (never vacuous). */
extern int krppc_poll_loops __attribute__((weak));
extern u32 krppc_poll_closed __attribute__((weak));
extern u32 krppc_poll_limited __attribute__((weak));
extern u32 krppc_poll_sum[2] __attribute__((weak));   /* skipped turns, cycles */
/* the tests' key: -1 both halves (default), 0 or 1 alone (x86: -k f4l=N) */
extern int krppcu_f4l;
int krppcu_f4l_have(void);		/* 1: the code has the key and both counters */
/* the halves a case runs: bit 0 f4l=0, bit 1 f4l=1; 0 with r->skip set ("no F4L yet ...") when none can run; notes
   f4l1=no_F4L_yet when only the first runs because the code has no F4L */
int krppcu_f4l_modes(struct krppcu_res *r);
int krppcu_f4l_set(int on);		/* sets the key (when it exists); returns the old value (0 without F4L) */
u64 krppcu_f4l_closed(void);		/* the counters, 0 without F4L */
u64 krppcu_f4l_limited(void);

/* ---- random numbers (krppcu_env.c) ---- */
typedef struct { uint32_t s; } krppcu_rng;
void krppcu_rng_seed(krppcu_rng *g, uint32_t seed);
uint32_t krppcu_rnd(krppcu_rng *g);
uint32_t krppcu_edge(krppcu_rng *g);	/* 0, 1, -1, 0x7FFFFFFF, 0x80000000, 16-bit and 8-bit edges */

/* ---- the emulator under test (krppcu_env.c) ---- */
/* The thin bus (no emulator boot): SH2Init on core 12 (krppc), BIOS ROM and both Work RAMs, memory.c's map
   (MappedMemoryInit, no cartridge), the block pool; 0 on success, idempotent. Cases set memory and cycles directly. */
int krppcu_env_init(void);
/* MSH2 / SSH2 as krppcu_env_init left them (a case that must not depend on the cases before it starts from these) */
extern SH2_struct krppcu_ctx0[2];
/* between cases: the interpreter's tables back to decode, page tags, pool and code area flushed, RAM zero */
void krppcu_env_reset(void);
/* SH2Core->Init() as the cases call it between runs. krppcu_fast_init (the console profile): after one whole Init only
   what a run can have changed goes back to decode: the Work RAM pages with a code tag and the BIOS tables, not all
   42 MB of tables (0.25 s on the console); the rest of krblk_init as it is. x86 compares every entry afterwards. */
extern int krppcu_fast_init;
void krppcu_core_init(void);

/* Test memory (Work RAM offsets): test blocks live in the code window at KRPPCU_PC; generated data addresses stay in
   a data window of each Work RAM. krppcu_mem_* save, restore and compare the data windows and both open rows. */
extern u32 lastHWRamBankCol, lastLWRamBankCol;   /* memory.c: the open row of each Work RAM */
#define KRPPCU_PC 0x06004000u		/* where test blocks live (High Work RAM) */
#define KRPPCU_CODE_OFF 0x3000u		/* code window: High Work RAM [0x3000, 0x5000) */
#define KRPPCU_CODE_WIN 0x2000u
#define KRPPCU_DATA_OFF 0xEF000u	/* data windows: [0xEF000, 0xF1000) of High and Low Work RAM */
#define KRPPCU_WIN 0x2000u
#define KRPPCU_DATA_MID 0xF0000u
typedef struct {
	uint8_t hw[KRPPCU_WIN], lw[KRPPCU_WIN];
	u32 row_hw, row_lw;
} krppcu_mem;
void krppcu_mem_save(krppcu_mem *m);
void krppcu_mem_load(const krppcu_mem *m);
/* 0 when equal, else the first difference in buf (rows=, or mem=<address>:<a>:<b>) */
int krppcu_mem_cmp(const krppcu_mem *a, const krppcu_mem *b, char *buf, unsigned size);
void krppcu_mem_fill(krppcu_rng *g);	/* random data windows */
uint32_t krppcu_mem_guard(void);	/* FNV of both Work RAMs but the code window: catches stray stores */
void krppcu_put_words(u32 pc, const u16 *w, int n);	/* instruction words into High Work RAM */

/* A test block in the pool's last slot (as krppc_selftest.c): n words at pc (High Work RAM), handlers from
   opcodeTable, the delay slot word when the last one has one. The words must be in memory too (krppcu_put_words). */
krblk *krppcu_block(u32 pc, const u16 *words, int n, u16 dslot);
/* compile it (the code area is emptied when full); 1 compiled, -1 not compiled. *native: instructions compiled
   natively (krppc_stats), may be NULL. */
int krppcu_compile(krblk *b, int *native);
/* one run of the compiled block on ctx (cycles < target or doNotInterrupt tested and cleared, as krblk_exec does) */
void krppcu_run_jit(SH2_struct *ctx, krblk *b);
/* the interpreter's run of the same block: the handlers in order, the loop test between them (krblk_exec) */
void krppcu_run_interp(SH2_struct *ctx, const krblk *b);
/* Run up to nblocks blocks from ctx's state on one core (H4 fuzzer, H6 lockstep): the block at PC is read from
   memory as the block core builds it (to the first block end or KRBLK_MAX_INSNS; every word its handler, the
   interpreter's table hooks are not used), compiled and run (KRPPCU_JIT) or run by the handlers (KRPPCU_INTERP),
   while cycles < target or doNotInterrupt. Returns the blocks run, -1 when PC left Work RAM / BIOS or a block did
   not compile. */
enum { KRPPCU_INTERP = 0, KRPPCU_JIT = 1 };
int krppcu_exec_blocks(int core, SH2_struct *ctx, int nblocks);

/* Contexts: whole SH2_struct compared, except `instruction` (the handlers are per word and never read it; SH2delay
   sets it, a native delay slot does not). 0 when equal, else the first differing field in buf. */
int krppcu_ctx_cmp(const SH2_struct *a, const SH2_struct *b, char *buf, unsigned size);
const char *krppcu_ctx_field(size_t off);	/* name of the field at byte off of SH2_struct */

/* ---- SH-2 word facts (krppcu_words.c) ---- */
extern u8 krppcu_kind[0x10000];	/* krppc_kind.c's table */
int krppcu_has_delay(u16 w);	/* a branch with a delay slot (krblk_flags KRBLK_DELAY) */
int krppcu_block_end(u16 w);	/* ends a block (KRBLK_END) */
/* The registers a word uses as memory addresses: bit r of *base = R[r] is a base (or the target of a pointer),
   bit r of *index = R[r] is an index added to a base (R0), *gbr = GBR is a base, *stack = R15 and VBR are used
   (exception entry / return). 0 when the word makes no data access through registers. */
int krppcu_addr_roles(u16 w, unsigned *base, unsigned *index, int *gbr, int *stack);
/* A random state for word w (and the delay slot word ds, or -1): registers random or edge values (edge != 0), the
   registers w and ds use as addresses pointed into a data window (High, Low Work RAM, their mirrors, BIOS reads),
   SR within 0x3F3, MACH / MACL near the mac saturation edges, the bus flag, the interrupt-return tracking, the cycle
   budget (often ending right after the block), the open rows and the page tags of the data windows. */
void krppcu_state(SH2_struct *ctx, krppcu_rng *g, u16 w, int ds, int edge);

#endif
