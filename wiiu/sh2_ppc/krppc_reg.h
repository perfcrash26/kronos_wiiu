/*  Wii U port of Kronos: the scratch registers of generated code (included by krppc_int.h). r0 and r3-r12 are free
    in a block and all lost in a call of C. An emitter takes a register by name (rget) before its first use and gives
    it back (rput) after its last, at the latest at the end of the SH-2 instruction: what a register holds across
    instructions is only ever a mirror of a context field (krppc.c, mirror_insn), which needs no ownership.

    Test builds (make KRPPC_REGCHECK=1: the unit tests; krppc_regcheck.c) check this while a block compiles: a
    register taken twice, an emitted instruction that names a register not taken, one still held at the end of an
    instruction or of an out-of-line part, one held across a call of C. Elsewhere rget and rput are nothing. The
    words emitted are the same. The shared stubs (emit_stubs) are written against the calling convention and not
    checked.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

#ifndef KRPPC_REG_H
#define KRPPC_REG_H

/* The names. The conventions of the stubs and of C fix XV, XA, XB, XC and XF; the others are plain temporaries. */
enum
{
   X0 = 0,     /* never a base, nor the first operand of addi / addis: there it means zero */
   XV = 3,     /* the value: what emit_load returns, most results; the link record at an exit; C's result */
   XA = 4,     /* the address of a memory access; the first argument of call_fn; the PC at an exit */
   XB = 5,     /* the value of a store; the second argument of call_fn */
   XC = 6,     /* regs.PC for the slow path of a memory access */
   X7 = 7, X8 = 8, X9 = 9, X10 = 10, X11 = 11,
   XF = 12     /* the function of call_fn; the high half of a variable's address */
};
#define XBIT(r) (1u << (r))

#ifdef KRPPC_REGCHECK
void krppc_rc_begin(void);          /* a block compile starts / ends: checked in between */
void krppc_rc_end(void);
void krppc_rc_get(int r);
void krppc_rc_put(int r);
void krppc_rc_call(u32 args);
void krppc_rc_insn_end(void);
void krppc_rc_word(u32 insn);
extern u32 krppc_rc_errors;         /* violations so far; the first one */
extern char krppc_rc_first[200];
extern int krppc_rc_quiet;           /* nothing to stderr (the checker's own test) */
#else
#define krppc_rc_begin()     ((void)0)
#define krppc_rc_end()       ((void)0)
#define krppc_rc_get(r)      ((void)0)
#define krppc_rc_put(r)      ((void)0)
#define krppc_rc_call(args)  ((void)(args))
#define krppc_rc_insn_end()  ((void)0)
#define krppc_rc_word(insn)  ((void)0)
#endif

static INLINE int rget(int r)
{
   krppc_rc_get(r);
   return r;
}

static INLINE void rput(int r)
{
   krppc_rc_put(r);
   (void)r;
}

static INLINE void rput2(int a, int b) { rput(a); rput(b); }
static INLINE void rput3(int a, int b, int c) { rput2(a, b); rput(c); }

/* C may run here and come back: every scratch register is lost. args (XBIT) are the ones handed over; they count as
   given back. Any other one held is an error. */
static INLINE void rcall(u32 args)
{
   krppc_rc_call(args);
}

#endif
