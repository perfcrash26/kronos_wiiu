/*  Wii U port of Kronos: the internal interface of the SH-2 to PowerPC recompiler, shared by its files (krppc.c the
    emission buffer, stubs, exits and block compile; krppc_mem.c memory accesses; krppc_ops.c native instructions;
    krppc_branch.c branches and out-of-line code; krppc_host_wiiu.c / krppc_host_sim.c the code area; krppc_selftest.c).
    The emitter state, the out-of-line records, the register use of generated code and the small emit helpers.
    Shared names are krppc_*; the short names the code uses are #defines here.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

#ifndef KRPPC_INT_H
#define KRPPC_INT_H

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh2core.h"
#include "memory.h"
#include "yabause.h"
#include "krblk.h"
#include "krppc.h"
#include "krppc_kind.h"
#include "krledger.h"
#include "krprobe.h"
#include "krprof.h"
#include "krhot.h"

#if defined(__wut__) && !defined(KRPPC_PLAIN_MEMORY)
#define BACKEND_WIIU 1
#endif

//////////////////////////////////////////////////////////////////////////////
// Emission buffer: a block is written here, then copied to the code cache at a place fixed beforehand.

#define BUF_WORDS 8192
#define COLD_MAX 128

void krppc_emit_word(u32 insn);
#define ppc_emit krppc_emit_word
#include "ppcemit/ppc_emitter.h"

enum { EXIT_MEM, EXIT_PC, EXIT_LINK, DELAY_FETCH, DELAY_RUN, RTS_TAIL, MEM_COLD };
enum { LNK_SITE, LNK_ORIG, LNK_NEXT, LNK_PC, LNK_TGT };   /* krblk.link[k][]; LNK_TGT: pool index of the block it is linked to */

typedef struct
{
   int type;
   int site;   /* the branch that leads here */
   u32 pc;     /* EXIT_PC, EXIT_LINK: the PC to store; DELAY_*: regs.PC during the delay slot (static target) */
   int dni;    /* EXIT_PC, EXIT_LINK: store doNotInterrupt = 1 (the last instruction set it) */
   int k;      /* EXIT_LINK: the link record of the block (0, 1), or -1 */
   int second; /* MEM_COLD: the second read of a mac: the first one's C may have stopped the run */
   int dyn;    /* DELAY_*, MEM_COLD: regs.PC is in memory already (a delay slot after a jump to a register) */
   int rts;    /* DELAY_*: rts: its interrupt-return tail runs after the delay slot */
   u32 addr;   /* DELAY_FETCH: the address of the delay slot */
   int size, store, ret;   /* MEM_COLD: the access, and where the code goes on */
   int flag;   /* MEM_COLD: a later access of the block counts on the bus flag (abus_known): the stub that stops the
                  block when C left it clear */
   int nslow, slow[4];     /* MEM_COLD: more sites that lead there */
   u16 pmeta;              /* profile (krprof.h): kind | index << 11 of the instruction it belongs to */
   u8 pcause;              /* profiler: KRX_* of an exit */
} cold_rec;

/* the emitter state: the block being compiled (krppc.c) */
typedef struct
{
   u32 buf[BUF_WORDS];
   int P;
   int overflow;
   u32 org;    /* word index in the code cache the buffer goes to */
   cold_rec cold[COLD_MAX];
   int ncold;
   int slow;   /* the instruction being compiled may call C (a memory function): test the dead byte after it */
   u32 pc;     /* its address, for regs.PC before such a call */
   int pc_mem; /* regs.PC is in memory already (a delay slot after a jump to a register): no store */
   int abus_known;   /* the bus flag is set: an access of this block was made and no C ran since */
   int abus_src;     /* the MEM_COLD record of the access that made abus_known (-1: none, or a test made it) */
   krblk *b;   /* the block being compiled */
   int copy;   /* krppc_compile_copy: every way out returns to the caller (no jump cache) */
   int nlink;
   int link_site[2];
   u32 link_pc[2];
   /* measurement (krppc_meas.h) */
   int tag;   /* KRPPC_TAG_* of the words emitted now (the cost measure of the simulator) */
   u8 tags[BUF_WORDS];
   u16 pcur;   /* profile (krprof.h): the instruction kind | index << 11 now; pmeta: per word, with tag << 8 */
   u16 pmeta[BUF_WORDS];
   int prof;   /* krprof_on when the block is compiled (exit sites, block marker) */
   u32 hot;    /* block hotness (krhot.h): address of the entry counter as generated code sees it, 0: none */
   int poll;   /* F4L: the block is a poll loop (krppc_poll_loops), its closed form at the back branch */
   struct krppc_poll_s { u16 cnt; s16 delta[16]; int form, size, m, disp, ds; } poll_info;
#ifdef KRPPC_SIM
   /* event counters (krprobe.h, x86 simulator): per word the SH-2 instruction kind it belongs to (0: exits and
      cold code), 0x8000 on the first word of each instruction */
   u16 kcur;
   u16 kinds[BUF_WORDS];
#endif
} krppc_emitter;
extern krppc_emitter krppc_J;
#define J krppc_J
#include "krppc_meas.h"   /* the measurement hooks: TAG, MEAS_* */

/* Context fields mirrored in scratch registers (krppc.c: mirror_insn): mirror[r] is the offset in SH2_struct of a
   field whose value r0/r3-r12 holds since generated code loaded or stored it there, or -1. */
#define MIRROR_REGS 13
extern int krppc_mirror[MIRROR_REGS];
#define mirror krppc_mirror

static INLINE void mirror_reset(void)
{
   int i;
   for (i = 0; i < MIRROR_REGS; i++)
      mirror[i] = -1;
}

extern u8 krppc_stop;   /* set when a compiled block is discarded; the memory stubs test and clear it after C */
/* the instruction kind of every SH-2 word (krppc_kinds_init) */
extern u8 krppc_kind_tab[0x10000];
#define kind krppc_kind_tab

//////////////////////////////////////////////////////////////////////////////
// Code cache (krppc.c; the area itself: krppc_host_wiiu.c / krppc_host_sim.c)

#define STUB_WORDS 1024

extern u32 *krppc_cc_host;
extern u32 krppc_cc_base;    /* its address as generated code sees it */
extern u32 krppc_cc_words;
extern u32 krppc_cc_used;
extern int krppc_cc_state;   /* 0 not tried, 1 ready, -1 not available */
#define cc_host  krppc_cc_host
#define cc_base  krppc_cc_base
#define cc_words krppc_cc_words
#define cc_used  krppc_cc_used
#define cc_state krppc_cc_state
/* read by the entry stub: the addresses of High and Low Work RAM, lastHWRamBankCol */
#define VARS_BYTES 16
#ifdef KRPPC_LAYOUT_STRESS
extern u32 *krppc_vars;
#define SIM_VARS_OFF 0x7FF8u
#else
extern u32 krppc_vars[4];
#define SIM_VARS_OFF 0u
#endif
#define vars krppc_vars
void krppc_vars_init(void);
#define vars_init krppc_vars_init
extern u32 lastHWRamBankCol, lastLWRamBankCol;   /* memory.c: the open row of each RAM */
extern u32 krppc_stub_run, krppc_stub_exit, krppc_stub_exit_ret, krppc_stub_exit_pc, krppc_stub_call;   /* word indices */
extern u32 krppc_stub_jump[2][2];  /* [cpu][the slot set doNotInterrupt]: a jump to the PC in XA (jump cache) */
extern u32 krppc_stub_mem[2][5];   /* [store][size]: the out-of-line part of a memory access */
extern u32 krppc_stub_mem_nf[2][5];   /* the same without the bus-flag stop (no later access counts on the flag) */
#define stub_run      krppc_stub_run
#define stub_exit     krppc_stub_exit
#define stub_exit_ret krppc_stub_exit_ret
#define stub_exit_pc  krppc_stub_exit_pc
#define stub_call     krppc_stub_call
#define stub_jump     krppc_stub_jump
#define stub_mem      krppc_stub_mem
#define stub_mem_nf   krppc_stub_mem_nf

/* the code-area backend (krppc_host_wiiu.c on the console, krppc_host_sim.c for the x86 simulator) */
u32 krppc_addr(const void *p);   /* a host address as generated code sees it */
u32 krppc_fn_addr(void *fn, int sig);
void krppc_mem_sync(void);
int krppc_cc_alloc(void);
void krppc_cc_commit(u32 org, const u32 *src, int n);
int krppc_other_thread(void);   /* the caller is not the thread that runs the emulation */
u32 krppc_host_run(SH2_struct *sh, krblk *b);   /* the entry stub on b's code */
#define A            krppc_addr
#define fn_addr      krppc_fn_addr
#define mem_sync     krppc_mem_sync
#define cc_alloc     krppc_cc_alloc
#define cc_commit    krppc_cc_commit
#define other_thread krppc_other_thread

static INLINE u32 here(void)
{
   return cc_base + (J.org + J.P) * 4;
}

//////////////////////////////////////////////////////////////////////////////
// Register use in generated code:
//   r31 the SH2_struct, r29 the cycle count (sh->cycles is stale while generated code runs, except around
//   calls of C), r26 target_cycles, r28/r27 High/Low Work RAM, r30 the address of lastHWRamBankCol, r1 the
//   frame of the entry stub; r0 and r3-r12 scratch (krppc_reg.h).

enum { RCTX = 31, RROW = 30, RCYC = 29, RHW = 28, RLW = 27, RBUD = 26 };
#include "krppc_reg.h"

/* the frame of the entry stub: 8 a scratch slot of the call stub, 24.. the saved r26-r31 */
#define FRAME 64
#define FRAME_T0 8
#define FRAME_T1 12
#define FRAME_T2 16
#define FRAME_SAVE(r) (24 + ((r) - 26) * 4)

#define OFF_R(n) ((int)offsetof(SH2_struct, regs.R) + (n) * 4)
#define OFF_SR   ((int)offsetof(SH2_struct, regs.SR))
#define OFF_GBR  ((int)offsetof(SH2_struct, regs.GBR))
#define OFF_VBR  ((int)offsetof(SH2_struct, regs.VBR))
#define OFF_MACH ((int)offsetof(SH2_struct, regs.MACH))
#define OFF_MACL ((int)offsetof(SH2_struct, regs.MACL))
#define OFF_PR   ((int)offsetof(SH2_struct, regs.PR))
#define OFF_PC   ((int)offsetof(SH2_struct, regs.PC))
#define OFF_CYC  ((int)offsetof(SH2_struct, cycles))
#define OFF_TGT  ((int)offsetof(SH2_struct, target_cycles))
#define OFF_DNI  ((int)offsetof(SH2_struct, doNotInterrupt))
#define OFF_ABUS ((int)offsetof(SH2_struct, isAccessingCPUBUS))
#define OFF_IRA  ((int)offsetof(SH2_struct, interruptReturnAddress))
#define OFF_BDEPTH ((int)offsetof(SH2_struct, branchDepth))

/* the context fields whose value scratch registers may mirror */
static INLINE int mirrored(int off)
{
   return (off >= OFF_R(0) && off <= OFF_R(15)) || off == OFF_SR || off == OFF_GBR || off == OFF_VBR ||
          off == OFF_MACH || off == OFF_MACL || off == OFF_PR;
}

static INLINE void ld_ctx(int h, int off)
{
   if (h < MIRROR_REGS && mirrored(off) && mirror[h] == off)
      return;   /* h holds it already */
   ppc_lwz(h, RCTX, off);
   if (h < MIRROR_REGS && mirrored(off))
      mirror[h] = off;
}

static INLINE void st_ctx(int h, int off)
{
   ppc_stw(h, RCTX, off);
   if (h < MIRROR_REGS && mirrored(off))
      mirror[h] = off;
}

#define LD(h, n)    ld_ctx(h, OFF_R(n))
#define ST(h, n)    st_ctx(h, OFF_R(n))
#define LDX(h, off) ld_ctx(h, off)
#define STX(h, off) st_ctx(h, off)

/* take scratch register r and load it from the context; store it there and give it back (_r: SH-2 register n) */
static INLINE int get_x(int r, int off)
{
   rget(r);
   ld_ctx(r, off);
   return r;
}

static INLINE void put_x(int r, int off)
{
   st_ctx(r, off);
   rput(r);
}

#define get_r(r, n) get_x(r, OFF_R(n))
#define put_r(r, n) put_x(r, OFF_R(n))

#include "krppc_sr.h"   /* SR: T, S, Q, M */

#define LO16(v) ((s32)(s16)(v))
#define HA16(v) ((((u32)(v)) - (u32)LO16(v)) >> 16)
/* A lis of HA16(v) pairs only with LO16(v) of the same v: LO16(v + k) under a lis of HA16(v) is wrong (0x10000 too
   low) whenever v + k crosses a 0x....8000 boundary, which depends on where the linker put v. For several fields
   at v, form the full address (lis_addr) and use plain offsets. */
void krppc_lis_addr(int d, u32 v);
void krppc_li32(int d, u32 v);
#define lis_addr krppc_lis_addr
#define li32     krppc_li32

static INLINE void jmp_abs(u32 target, int lk)
{
   s32 off = (s32)(target - here());
   ppc_bx((u32)off >> 2, 0, lk);
}

static INLINE int bc_fwd(int bo, int bi)
{
   ppc_bcx(bo, bi, 0, 0, 0);
   return J.P - 1;
}

static INLINE int b_fwd(void)
{
   ppc_bx(0, 0, 0);
   return J.P - 1;
}

void krppc_patch(int site, int target);
cold_rec *krppc_cold_new(int type, int site);
#define patch    krppc_patch
#define cold_new krppc_cold_new

/* stubs, code cache state (krppc.c) */
int krppc_cc_ready(void);
#define cc_ready krppc_cc_ready

/* memory access (krppc_mem.c) */
void krppc_emit_mem_stub(int size, int store, int flag);
int krppc_emit_load(int size);
void krppc_emit_store(int size);
void krppc_emit_mem_cold(const cold_rec *r);
#define emit_mem_stub krppc_emit_mem_stub
#define emit_load     krppc_emit_load
#define emit_store    krppc_emit_store
#define emit_mem_cold krppc_emit_mem_cold

/* native instructions (krppc_ops.c) */
int krppc_sets_dni(int k);
int krppc_emit_native(int k, u32 insn, u32 pc);
int krppc_pure_kind(int k);
void krppc_emit_depth_inc(void);
#define sets_dni    krppc_sets_dni
#define emit_native krppc_emit_native
#define pure_kind   krppc_pure_kind
#define emit_depth_inc krppc_emit_depth_inc

/* leaving and linking (krppc.c) */
void krppc_exit_pc(u32 pc, int dni);
void krppc_call_fn(void *fn, int sig);
void krppc_end_link(u32 pc, int nocheck);
void krppc_store_dni(void);
u32 krppc_link_rec(int k);
#define exit_pc   krppc_exit_pc
#define call_fn   krppc_call_fn
#define end_link  krppc_end_link
#define store_dni krppc_store_dni
#define link_rec  krppc_link_rec

/* branches, out-of-line code, count loops (krppc_branch.c) */
int krppc_emit_branch(krblk *b, int k, u32 insn, u32 pc);
void krppc_emit_cold(const cold_rec *r);
int krppc_count_loop(const krblk *b, int *rn, int *ds);
void krppc_emit_count_loop(const krblk *b, int rn, int cpi, int ds);
/* F4L: poll loops (krppc_poll.c): the scan (read: form 1 @Rm, 2 @(R0,Rm), 3 @(disp,GBR), 4 @(disp,Rm); counters
   and their delta per turn), the snapshot at the block's start, the closed form at its back branch */
typedef struct krppc_poll_s krppc_poll;
int krppc_poll_loop(const krblk *b, krppc_poll *p);
void krppc_emit_poll_entry(const krblk *b);
void krppc_emit_poll_closed(const krblk *b, const krppc_poll *p);
extern u32 krppc_poll_snap[2][8];   /* per CPU: the turn's start (cycles, rows, bus flag), C, the budget's turns */
#define emit_branch     krppc_emit_branch
#define emit_cold       krppc_emit_cold
#define count_loop      krppc_count_loop
#define emit_count_loop krppc_emit_count_loop
#define poll_loop       krppc_poll_loop
#define emit_poll_entry krppc_emit_poll_entry
#define emit_poll_closed krppc_emit_poll_closed

#endif
