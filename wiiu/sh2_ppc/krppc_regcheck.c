/*  Wii U port of Kronos: the scratch-register checker of the recompiler (krppc_reg.h), built with KRPPC_REGCHECK=1
    (test builds only). It follows rget / rput / rcall while a block compiles and decodes every emitted word: each
    scratch register an instruction names (read or written) must be held. Violations go to stderr (the first 20),
    are counted in krppc_rc_errors, and a summary is printed when the process ends.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

#include "krppc_int.h"

#ifdef KRPPC_REGCHECK

#define SCRATCH 0x1FF9u   /* r0, r3-r12 */

u32 krppc_rc_errors;
char krppc_rc_first[200];
int krppc_rc_quiet;
static u32 held;
static int on;
static u64 n_words, n_blocks;

static void fail(const char *what, u32 regs)
{
   char s[200];
   snprintf(s, sizeof(s), "%s: regs=%04x held=%04x block=%08x insn=%d kind=%s word=%d", what, (unsigned)regs,
            (unsigned)held, J.b ? (unsigned)J.b->pc : 0u, J.pcur >> 11, krppc_kind_name[J.pcur & 0xFF], J.P);
   if (!krppc_rc_errors++)
      memcpy(krppc_rc_first, s, sizeof(s));
   if (krppc_rc_errors <= 20 && !krppc_rc_quiet)
      fprintf(stderr, "krppc regcheck: %s\n", s);
}

static void summary(void)
{
   fprintf(stderr, "krppc regcheck: blocks=%llu words=%llu errors=%u first=%s\n", (unsigned long long)n_blocks,
           (unsigned long long)n_words, (unsigned)krppc_rc_errors, krppc_rc_errors ? krppc_rc_first : "-");
}

void krppc_rc_begin(void)
{
   static int reg;
   if (!reg)
   {
      reg = 1;
      atexit(summary);
   }
   held = 0;
   on = 1;
   n_blocks++;
}

void krppc_rc_end(void)
{
   on = 0;
}

void krppc_rc_get(int r)
{
   if (!on)
      return;
   if (!(SCRATCH >> r & 1))
      fail("not a scratch register", XBIT(r));
   if (held & XBIT(r))
      fail("taken twice", XBIT(r));
   held |= XBIT(r);
}

void krppc_rc_put(int r)
{
   if (!on)
      return;
   if (!(held & XBIT(r)))
      fail("given back but not held", XBIT(r));
   held &= ~XBIT(r);
}

void krppc_rc_call(u32 args)
{
   if (!on)
      return;
   if (held & ~args)
      fail("held across a call of C", held & ~args);
   if (args & ~held)
      fail("call argument not held", args & ~held);
   held = 0;
}

void krppc_rc_insn_end(void)
{
   if (on && held)
   {
      fail("held at the end of an instruction", held);
      held = 0;
   }
}

/* the general registers a word names (the forms of ppcemit/ppc_emit.h) */
static u32 named(u32 insn)
{
   const int op = insn >> 26, xo = (insn >> 1) & 0x3FF;
   const u32 d = XBIT((insn >> 21) & 31), a = XBIT((insn >> 16) & 31), b = XBIT((insn >> 11) & 31);
   const u32 a0 = a == 1 ? 0 : a;   /* rA = 0 means zero: addi, addis, loads and stores */

   switch (op)
   {
   case 16: case 18: case 19:
      return 0;
   case 10: case 11:                             /* cmpli cmpi */
      return a;
   case 14: case 15:                             /* addi addis */
      return d | a0;
   case 23:                                      /* rlwnm */
      return d | a | b;
   case 31:
      switch (xo)
      {
      case 19: case 144: case 339: case 467:     /* mfcr mtcrf mfspr mtspr */
         return d;
      case 0: case 32:                           /* cmp cmpl */
         return a | b;
      case 26: case 922: case 954: case 824: case 104: case 200: case 202: case 232: case 234:
         return d | a;                           /* cntlzw extsh extsb srawi neg subfze addze subfme addme */
      case 23: case 87: case 279: case 343: case 151: case 215: case 407:
         return d | a0 | b;                      /* indexed loads and stores */
      }
      return d | a | b;
   }
   if (op >= 32 && op <= 45)
      return d | a0;
   return d | a;                                 /* mulli subfic addic, rlwimi rlwinm, ori .. andis. */
}

void krppc_rc_word(u32 insn)
{
   u32 bad;
   if (!on)
      return;
   n_words++;
   bad = named(insn) & SCRATCH & ~held;
   if (bad)
      fail("used but not held", bad);
}

#endif
