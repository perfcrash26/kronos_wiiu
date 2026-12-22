/*  Wii U port of Kronos: the SH-2 to PowerPC recompiler on top of the block cache of krblk.c.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later). The code generator follows the one of our
    Yabause Wii U port (sh2_ppc/sh2ppc.c there), the instruction encoders are nullDC's (ppcemit/, MIT).
    Without KRONOS_SH2PPC the block cache runs alone and the krppc_ functions are nothing.

    WHAT THE CODE DOES

    A block of krblk.c becomes PowerPC code that makes the same calls and changes as the block loop of
    krblk.c, in the same order: instructions it knows are done natively on the context (registers, SR, MACH,
    MACL, cycles, the branch at the end with its delay slot), the others call the block's own handler. Between
    any two instructions it makes the loop test of the interpreter (cycles < target_cycles || doNotInterrupt)
    and leaves when it fails. It also leaves, with everything in memory, when a handler did not step PC by 2,
    when a call of C discarded the block, and after a jump to a register.

    When the next PC is known at the end of a block, the loop test is followed by a direct jump: back to C
    with a link record until C, running the block at that PC next, points the jump at it (krppc_link); the
    jumps into a block are pointed back when it is discarded. So a 32-cycle slice usually enters and leaves
    generated code once.

    While the code runs the cycle count lives in a host register; it is written to the context before every
    call of C and read back after (with target_cycles, which a handler may also change). High Work RAM is
    accessed inline; Low Work RAM and the calls of the memory functions go through shared stubs, which after a
    call of C make the next loop test fail when a block was discarded or the bus flag was cleared.

    The cost measure on x86: krppc_sim.c counts the PowerPC instructions run per kind of code (KRPPC_TAG_*) and
    the calls of C; kronos_bench prints them (SH2COST).

    WHERE IT RUNS

    Wii U: in the codegen area given by the platform layer (krppc_set_host, see sh2ppc_host.h of the Yabause
    port: wiiu/common/codegen_wiiu.c). Elsewhere (x86): plain memory, run by the simulator of krppc_sim.c,
    so that the generated code is checked against the interpreter on the development host. */
#ifndef KRPPC_H
#define KRPPC_H

#include "krblk.h"

#ifdef KRONOS_SH2PPC
#include <stdint.h>

extern int krppc_active;      /* compile blocks (core 12, and 13 with the stop test) */
void krppc_init(void);
void krppc_reset(void);
/* counts code-area resets (krppc_reset): code of a block from before is gone (F5: never revived) */
extern u32 krppc_cc_gen;
void krppc_discarded(krblk *b);
/* before the slot of the discarded block b is reused: 0 while b is still a link target, else b leaves the link
   lists (1) */
int krppc_reclaim(krblk *b);
extern int krppc_native_mac;   /* mac.l / mac.w as PowerPC code (default 1) */
/* Read when a block is compiled (default 1; bench jitbus=0 / jitloop=0):
   krppc_bus_fix: a memory access through C leaves the block when the bus flag is clear afterwards only if a later
   access of the block counts on the flag (else the run goes on: Sonic R's slave FTCSR poll left generated code on
   every iteration); krppc_count_loops: dt Rn; bf self loops run their whole iterations at once (closed form) */
extern int krppc_bus_fix, krppc_count_loops;
/* F4L, the closed form of poll loops (default 1; bench f4l=0 / 1, read when a block is compiled; krppc_poll.c): a
   self-loop on T that reads one Work RAM word or FTCSR and stores nothing adds at its back branch the turns left
   before the budget (FTCSR: before the timer's next event). krppc_poll_closed counts the closed forms taken,
   krppc_poll_limited those the timer cut short (the tests: wiiu/tests/krppc case_f4l.c) */
extern int krppc_poll_loops;
extern u32 krppc_poll_closed, krppc_poll_limited;
extern u32 krppc_poll_sum[2];   /* the turns and the cycles the closed forms skipped */
/* The jump cache (default 1; bench jitjc=0, read when a block is compiled and when an entry is filled): jmp, jsr, braf,
   bsrf and rts look their target up in generated code, in a table per CPU of the blocks such jumps led to: entry
   KRPPC_JC_SLOT(target) = the target's PC with its mirror bits and the address of its block's code. A jump that misses
   returns KRPPC_REC_JUMP and krppc_link fills the entry with the block that runs next. An entry is cleared when its
   block is discarded (any thread), all of them when the code area is emptied. A cleared entry holds a PC of another slot:
   no target matches it. */
#define KRPPC_JC_N 4096u
#define KRPPC_JC_SLOT(pc) (((pc) >> 1) & (KRPPC_JC_N - 1))
typedef struct { u32 pc, code; } krppc_jc_ent;
extern krppc_jc_ent krppc_jc[2][KRPPC_JC_N];
extern int krppc_jump_cache;
#define KRPPC_REC_JUMP 0xFFFFFFFFu
/* the mac.l / mac.w code against their handlers (bench jitselftest=1): 0 and "ok ..." in msg when they agree */
int krppc_selftest(char *msg, unsigned size);
/* compile b; 1 done, 0 the code cache is full, -1 the block is not compiled (runs by its handlers) */
int krppc_compile(SH2_struct *sh, krblk *b);
/* compile b, a copy no table or link list holds (a measurement replay, krreplay.h): as krppc_compile, and *words gets
   the size of its code. Its direct jumps are never linked, so every way out of it returns to the caller of krppc_run
   (the link record it returns is void). It gets no hotness counter. */
int krppc_compile_copy(SH2_struct *sh, krblk *b, u32 *words);
/* run the compiled block at b (cycles < target or doNotInterrupt has been tested and doNotInterrupt cleared).
   Returns 0, or the link record of the direct jump the code left by, or KRPPC_REC_JUMP (a jump through a register that
   missed the jump cache): the caller passes it to krppc_link with the block it runs next, if that is the next thing it
   does (same flush generation). */
u32 krppc_run(SH2_struct *sh, krblk *b);
void krppc_link(u32 rec, krblk *target);
/* krppc_discarded called from another thread (the SCU DMA of the SCSP thread) only queues the block: the
   thread that runs the code calls krppc_drain while krppc_pending is set, before it runs or links a block.
   It returns 1 when the queue overflowed: the caller then empties the code cache. */
extern volatile int krppc_pending;
int krppc_drain(void);

extern u64 krppc_stats[16];
enum { KRPPC_ST_COMPILED, KRPPC_ST_INSNS, KRPPC_ST_NATIVE, KRPPC_ST_WORDS, KRPPC_ST_FLUSHES, KRPPC_ST_ENTERS,
       KRPPC_ST_FALLBACK, KRPPC_ST_LINKS, KRPPC_ST_UNLINKS, KRPPC_ST_DEFERRED, KRPPC_ST_JC_FILLS, KRPPC_ST_JC_CLEARS };

typedef struct
{
   /* the area generated code may live in: 1 and its address and size in bytes, or 0 */
   int (*area)(void **base, uint32_t *bytes);
   /* copy words 32-bit words to dst inside the area and make them ready to run */
   void (*commit)(uint32_t *dst, const uint32_t *src, int words);
} krppc_host_ops;
void krppc_set_host(const krppc_host_ops *ops);

enum { KRPPC_SIG_CTX, KRPPC_SIG_RD8, KRPPC_SIG_RD16, KRPPC_SIG_RD32, KRPPC_SIG_WR8, KRPPC_SIG_WR16, KRPPC_SIG_WR32 };

#if !defined(__wut__) || defined(KRPPC_PLAIN_MEMORY)
#define KRPPC_SIM 1
enum { KRPPC_SIMR_CTX, KRPPC_SIMR_T2, KRPPC_SIMR_BYTES, KRPPC_SIMR_STACK, KRPPC_SIMR_CODE, KRPPC_SIMR_WORDS };
typedef struct
{
   u32 base;
   u32 size;
   void *host;
   int kind;
} krppc_region;
#define KRPPC_SIM_FN_BASE  0x40000000u  /* + 16 * index of a registered function */
#define KRPPC_SIM_MAGIC_LR 0xFFFFFFF0u
void krppc_sim_region(u32 base, u32 size, void *host, int kind);
u32 krppc_sim_addr(const void *host);
u32 krppc_sim_fn(void *fn, int sig);
u32 krppc_sim_run(u32 pc, u32 r3, u32 r4, u32 r5);
extern u64 krppc_sim_count[4];
/* the cost measure: every word of the code cache has a tag (KRPPC_TAG_*, set by the code generator); the
   simulator counts the instructions it runs per tag, and the calls of C per signature (KRPPC_SIG_*). It counts
   instructions only: no pipeline, cache or branch prediction effects. */
enum { KRPPC_TAG_STUB, KRPPC_TAG_BODY, KRPPC_TAG_TEST, KRPPC_TAG_MEM, KRPPC_TAG_CALL, KRPPC_TAG_N };
extern const u8 *krppc_sim_tags;
extern u64 krppc_sim_cat[8];
extern u64 krppc_sim_calls[8];
/* event counters (krprobe.h, probe=1): per word of the code area the instructions run there, the stub
   instructions run after it (attributed to the block word that went there), the calls of C from it; the owner of
   each word (pc | cpu, 0 stubs); generated code's own Work RAM accesses [0 High / 1 Low][read / write] */
extern u32 *krppc_sim_wcount, *krppc_sim_wstub, *krppc_sim_wcall;
extern const u32 *krppc_sim_owner;
extern u32 krppc_sim_words;
extern u64 krppc_sim_mem[2][2];
void krppc_probe_fold(void);
/* codegen golden (H13): called with every image the code generator commits (org 0 and b NULL: the stubs, else block b, before
   any link patches it): words, simulator tags, instruction kinds, profile meta, word count */
typedef void (*krppc_commit_fn)(u32 org, const krblk *b, const u32 *words, const u8 *tags, const u16 *kinds, const u16 *meta, int n);
extern krppc_commit_fn krppc_sim_commit_hook;
extern u32 krppc_sim_stub_words;   /* the stubs' size (words from 0) */
extern u32 krppc_sim_stub_fns;    /* functions registered by then (krppc_sim_fn: the stubs' memory functions) */
int krppc_sim_fn_count(void);
void krppc_sim_fn_truncate(int n);   /* forget the functions registered after the first n (H13) */
#endif

#else
#define krppc_active 0
static INLINE void krppc_init(void) { }
static INLINE void krppc_reset(void) { }
#define krppc_cc_gen 0u
static INLINE void krppc_discarded(krblk *b) { (void)b; }
static INLINE int krppc_reclaim(krblk *b) { (void)b; return 1; }
static INLINE int krppc_compile(SH2_struct *sh, krblk *b) { (void)sh; (void)b; return -1; }
static INLINE int krppc_compile_copy(SH2_struct *sh, krblk *b, u32 *words) { (void)sh; (void)b; *words = 0; return -1; }
static INLINE u32 krppc_run(SH2_struct *sh, krblk *b) { (void)sh; (void)b; return 0; }
static INLINE void krppc_link(u32 rec, krblk *target) { (void)rec; (void)target; }
#define krppc_pending 0
#define KRPPC_REC_JUMP 0xFFFFFFFFu
static INLINE int krppc_drain(void) { return 0; }
#endif

#endif
