/*  Wii U port of Kronos: busy-wait loop analysis for the SH-2 block cache (krblk.c).

    A busy-wait loop is a short block that branches back to its own start and only reads memory (no stores,
    calls, traps or SR loads). For such a block, krloop_scan finds the addresses it polls as sums of registers,
    constants and its own literals; krloop_value gives their values for a CPU's registers now. The span
    scheduler (krsched.c) marks the polled Work RAM pages as watched, the guest profiler (krprof) names the loops.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause).
*/
#ifndef KRLOOP_H
#define KRLOOP_H

#include "sh2core.h"
#include "krblk.h"

#define KRLOOP_LOADS 10

/* an operand of a polled address: LS_REG R[r] at the loop's start, LS_CONST a, LS_LIT the sz-byte literal at a
   (sign-extended), LS_GBR; plus off */
enum { LS_UNK, LS_REG, LS_CONST, LS_LIT, LS_GBR };
typedef struct
{
   u8 k, r, sz, pad;
   u32 a;
   s32 off;            /* added to the value */
} krloop_sym;
typedef struct
{
   u8 sz, nop;
   krloop_sym op[2];   /* the address is the sum of the operands */
} krloop_load;
typedef struct
{
   u16 cnt;            /* the counting registers */
   u8 dt;              /* the counting register of the block's dt, 16 none */
   u8 nload;
   s32 delta[16];      /* per pass, for the counting registers */
   krloop_load load[KRLOOP_LOADS];
} krloop_info;

/* 1: b is a busy-wait loop (a self-loop without stores, calls, traps or SR loads) */
int krloop_is_idle(const krblk *b);
/* 2: a busy-wait loop, 3: another block that branches back to its own start, 1: anything else */
int krloop_class(const krblk *b);
/* 1 when b is a self-loop whose loads krloop_scan could follow (*out: its counting registers and loads) */
int krloop_scan(const krblk *b, krloop_info *out);
/* the value of an operand for sh's registers now */
u32 krloop_value(const SH2_struct *sh, const krloop_sym *s);

#endif
