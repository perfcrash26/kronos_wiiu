/*  Wii U port of Kronos: native instructions of the SH-2 to PowerPC recompiler (krppc.c). The PowerPC sequence of
    each SH-2 instruction kind compiled inline (emit_native: data moves, arithmetic, logic, shifts, compares, the
    T bit, control and system registers, loads and stores through krppc_mem.c), mac.l / mac.w (emit_mac), and
    which handlers set doNotInterrupt or touch nothing but registers.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

#include "krppc_int.h"

//////////////////////////////////////////////////////////////////////////////
// Native instructions. They work on the context; T is bit 0 of SR in memory.

static void set_t(int h)   /* T = h (0 or 1) */
{
   LDX(9, OFF_SR);
   ppc_rlwimi(9, h, 0, 31, 31);
   STX(9, OFF_SR);
}

/* handlers that call SH2next: the loop runs the next instruction whatever the cycle count */
int sets_dni(int k)
{
   switch (k)
   {
   case KRK_ldcgbr: case KRK_ldsmach: case KRK_ldsmacl: case KRK_stcgbr: case KRK_stcsr: case KRK_stcvbr:
   case KRK_stsmach: case KRK_stsmacl: case KRK_stspr:
   case KRK_ldcmgbr: case KRK_ldcmvbr: case KRK_ldsmmach: case KRK_stcmgbr: case KRK_stcmsr: case KRK_stcmvbr:
   case KRK_stsmmach: case KRK_stsmmacl: case KRK_stsmpr:
      return 1;
   }
   return 0;
}

/* if (interruptReturnAddress != 0) branchDepth++ (bsr, jsr, lds to PR: Kronos's interrupt-return tracking) */
static void emit_depth_inc(void)
{
   int s;

   LDX(0, OFF_IRA);
   ppc_cmpwi(0, 0);
   s = bc_fwd(BO_TRUE, BI_CR0_EQ);
   ppc_lha(3, RCTX, OFF_BDEPTH);
   ppc_addi(3, 3, 1);
   ppc_sth(3, RCTX, OFF_BDEPTH);
   patch(s, J.P);
}

/* mac.l @Rm+,@Rn+ (size 4) / mac.w @Rm+,@Rn+ (size 2) as SH2macl / SH2macw do it: the read at Rn, Rn += size
   (in the context before the second read, whose slow path may look), the read at Rm (Rm == Rn: the stepped
   address, stepped again), the multiply-accumulate. Both reads are full accesses of emit_load (fast path, slow
   path, row cycles); the first value waits in the frame across the second (a slow path calls C). The bus flag
   is tested again for the second read: C in the first one's slow path may have cleared it.
   mac.l: MACH:MACL += (s64)m0 * m1; S = 1: a sum outside the signed 48-bit range (its high word + 0x8000 above
   0xFFFF) becomes 0x00007FFF_FFFFFFFF, or 0xFFFF8000_00000000 when the product is negative.
   mac.w: S = 0: MACH:MACL += the sign-extended 16x16 product; S = 1: MACL += product with signed 32-bit
   saturation (0x7FFFFFFF / 0x80000000 by the product's sign), MACH as it is. */
static void emit_mac(int size, int n, int m)
{
   int s1, s2;

   LD(4, n);
   emit_load(size);
   ppc_stw(3, 1, FRAME_T2);
   LD(5, n);
   ppc_addi(5, 5, size);
   ST(5, n);
   LD(4, m);
   J.abus_known = 0;
   emit_load(size);
   J.cold[J.abus_src].second = 1;
   LD(5, m);
   ppc_addi(5, 5, size);
   ST(5, m);
   ppc_lwz(4, 1, FRAME_T2);
   LDX(8, OFF_MACL);
   LDX(9, OFF_MACH);
   LDX(10, OFF_SR);
   ppc_mullw(6, 3, 4);
   if (size == 4)
   {
      ppc_mulhwx(7, 3, 4, 0);
      ppc_addcx(8, 8, 6, 0, 0);
      ppc_addex(9, 9, 7, 0, 0);
      ppc_andi(0, 10, 2);
      s1 = bc_fwd(BO_TRUE, BI_CR0_EQ);         /* S = 0 */
      ppc_srawi(11, 9, 15);
      ppc_addi(11, 11, 1);
      ppc_cmplwi(11, 1);
      s2 = bc_fwd(BO_FALSE, BI_CR0_GT);        /* within 48 bits */
      ppc_srawi(12, 7, 31);
      ppc_nor(8, 12, 12);
      ppc_xori(9, 12, 0x7FFF);
      patch(s1, J.P);
      patch(s2, J.P);
   }
   else
   {
      ppc_andi(0, 10, 2);
      s1 = bc_fwd(BO_TRUE, BI_CR0_EQ);         /* S = 0 */
      ppc_add(11, 8, 6);
      ppc_xor(12, 8, 11);
      ppc_xor(7, 6, 11);
      ppc_and_(12, 12, 7);                     /* LT: signed overflow */
      ppc_mr(8, 11);
      s2 = bc_fwd(BO_FALSE, BI_CR0_LT);
      ppc_srawi(7, 6, 31);
      ppc_xoris(8, 7, 0x7FFF);
      ppc_xori(8, 8, 0xFFFF);
      patch(s2, J.P);
      s2 = b_fwd();
      patch(s1, J.P);
      ppc_srawi(7, 6, 31);
      ppc_addcx(8, 8, 6, 0, 0);
      ppc_addex(9, 9, 7, 0, 0);
      patch(s2, J.P);
   }
   STX(8, OFF_MACL);
   STX(9, OFF_MACH);
}

/* r0 = bit b (0 LT, 1 GT, 2 EQ) of cr0 */
static void cr0_bit(int d, int b)
{
   ppc_mfcr(d);
   ppc_rlwinm(d, d, b + 1, 31, 31);
}

/* the instruction at pc as PowerPC code; returns the cycles its handler counts, 0 when the kind is left to
   the handler (nothing emitted) */
int emit_native(int k, u32 insn, u32 pc)
{
   const int n = (insn >> 8) & 15, m = (insn >> 4) & 15, imm = insn & 0xFF, d4 = insn & 15;
   int c = 1, t, size = 4;

   J.pc = pc;
   J.slow = 0;
   TAG(BODY);

   switch (k)
   {
   case KRK_nop:
      break;
   case KRK_mov:
      LD(3, m);
      ST(3, n);
      break;
   case KRK_movi:
      ppc_li(3, (s8)imm);
      ST(3, n);
      break;
   case KRK_mova:
      li32(3, ((pc + 4) & 0xFFFFFFFC) + (imm << 2));
      ST(3, 0);
      break;
   case KRK_add:
      LD(3, n); LD(4, m);
      ppc_add(3, 3, 4);
      ST(3, n);
      break;
   case KRK_addi:
      LD(3, n);
      ppc_addi(3, 3, (s8)imm);
      ST(3, n);
      break;
   case KRK_sub:
      LD(3, n); LD(4, m);
      ppc_subf(3, 4, 3);
      ST(3, n);
      break;
   case KRK_y_and:
      LD(3, n); LD(4, m);
      ppc_and(3, 3, 4);
      ST(3, n);
      break;
   case KRK_y_or:
      LD(3, n); LD(4, m);
      ppc_or(3, 3, 4);
      ST(3, n);
      break;
   case KRK_y_xor:
      LD(3, n); LD(4, m);
      ppc_xor(3, 3, 4);
      ST(3, n);
      break;
   case KRK_andi:
      LD(3, 0);
      ppc_andi(3, 3, imm);
      ST(3, 0);
      break;
   case KRK_ori:
      LD(3, 0);
      ppc_ori(3, 3, imm);
      ST(3, 0);
      break;
   case KRK_xori:
      LD(3, 0);
      ppc_xori(3, 3, imm);
      ST(3, 0);
      break;
   case KRK_y_not:
      LD(3, m);
      ppc_nor(3, 3, 3);
      ST(3, n);
      break;
   case KRK_neg:
      LD(3, m);
      ppc_neg(3, 3);
      ST(3, n);
      break;
   case KRK_extsb:
      LD(3, m);
      ppc_extsb(3, 3);
      ST(3, n);
      break;
   case KRK_extsw:
      LD(3, m);
      ppc_extsh(3, 3);
      ST(3, n);
      break;
   case KRK_extub:
      LD(3, m);
      ppc_rlwinm(3, 3, 0, 24, 31);
      ST(3, n);
      break;
   case KRK_extuw:
      LD(3, m);
      ppc_rlwinm(3, 3, 0, 16, 31);
      ST(3, n);
      break;
   case KRK_swapb:
      LD(4, m);
      ppc_rlwinm(3, 4, 0, 0, 15);
      ppc_rlwimi(3, 4, 8, 16, 23);
      ppc_rlwimi(3, 4, 24, 24, 31);
      ST(3, n);
      break;
   case KRK_swapw:
      LD(3, m);
      ppc_rotlwi(3, 3, 16);
      ST(3, n);
      break;
   case KRK_xtrct:
      LD(4, n); LD(5, m);
      ppc_srwi(3, 4, 16);
      ppc_rlwimi(3, 5, 16, 0, 15);
      ST(3, n);
      break;
   case KRK_shll2: case KRK_shll8: case KRK_shll16:
      t = k == KRK_shll2 ? 2 : k == KRK_shll8 ? 8 : 16;
      LD(3, n);
      ppc_slwi(3, 3, t);
      ST(3, n);
      break;
   case KRK_shlr2: case KRK_shlr8: case KRK_shlr16:
      t = k == KRK_shlr2 ? 2 : k == KRK_shlr8 ? 8 : 16;
      LD(3, n);
      ppc_srwi(3, 3, t);
      ST(3, n);
      break;
   case KRK_shll: case KRK_shal:
      LD(3, n);
      ppc_srwi(0, 3, 31);
      ppc_slwi(3, 3, 1);
      ST(3, n);
      set_t(0);
      break;
   case KRK_shlr: case KRK_shar:
      LD(3, n);
      ppc_rlwinm(0, 3, 0, 31, 31);
      if (k == KRK_shlr)
         ppc_srwi(3, 3, 1);
      else
         ppc_srawi(3, 3, 1);
      ST(3, n);
      set_t(0);
      break;
   case KRK_rotl:
      LD(3, n);
      ppc_rotlwi(3, 3, 1);
      ST(3, n);
      ppc_rlwinm(0, 3, 0, 31, 31);
      set_t(0);
      break;
   case KRK_rotr:
      LD(3, n);
      ppc_rlwinm(0, 3, 0, 31, 31);
      ppc_rotlwi(3, 3, 31);
      ST(3, n);
      set_t(0);
      break;
   case KRK_rotcl:
      LD(3, n);
      LDX(9, OFF_SR);
      ppc_srwi(0, 3, 31);
      ppc_slwi(3, 3, 1);
      ppc_rlwimi(3, 9, 0, 31, 31);
      ST(3, n);
      ppc_rlwimi(9, 0, 0, 31, 31);
      STX(9, OFF_SR);
      break;
   case KRK_rotcr:
      LD(3, n);
      LDX(9, OFF_SR);
      ppc_rlwinm(0, 3, 0, 31, 31);
      ppc_srwi(3, 3, 1);
      ppc_rlwimi(3, 9, 31, 0, 0);
      ST(3, n);
      ppc_rlwimi(9, 0, 0, 31, 31);
      STX(9, OFF_SR);
      break;
   case KRK_dt:
      LD(3, n);
      ppc_addi(3, 3, -1);
      ST(3, n);
      ppc_cntlzw(0, 3);
      ppc_srwi(0, 0, 5);
      set_t(0);
      break;
   case KRK_cmpeq:
      LD(3, n); LD(4, m);
      ppc_xor(0, 3, 4);
      ppc_cntlzw(0, 0);
      ppc_srwi(0, 0, 5);
      set_t(0);
      break;
   case KRK_cmpim:
      LD(3, 0);
      ppc_addi(0, 3, -(s32)(s8)imm);
      ppc_cntlzw(0, 0);
      ppc_srwi(0, 0, 5);
      set_t(0);
      break;
   case KRK_cmpge: case KRK_cmpgt: case KRK_cmphs: case KRK_cmphi:
      LD(3, n); LD(4, m);
      if (k == KRK_cmpge || k == KRK_cmpgt)
         ppc_cmpw(3, 4);
      else
         ppc_cmplw(3, 4);
      ppc_mfcr(0);
      if (k == KRK_cmpgt || k == KRK_cmphi)
         ppc_rlwinm(0, 0, 2, 31, 31);    /* GT */
      else
      {
         ppc_rlwinm(0, 0, 1, 31, 31);    /* not LT */
         ppc_xori(0, 0, 1);
      }
      set_t(0);
      break;
   case KRK_cmppz:
      LD(3, n);
      ppc_srwi(0, 3, 31);
      ppc_xori(0, 0, 1);
      set_t(0);
      break;
   case KRK_cmppl:
      LD(3, n);
      ppc_neg(0, 3);
      ppc_andc(0, 0, 3);
      ppc_srwi(0, 0, 31);
      set_t(0);
      break;
   case KRK_tst:
      LD(3, n); LD(4, m);
      ppc_and(0, 3, 4);
      ppc_cntlzw(0, 0);
      ppc_srwi(0, 0, 5);
      set_t(0);
      break;
   case KRK_tsti:
      LD(3, 0);
      ppc_andi(0, 3, imm);
      ppc_cntlzw(0, 0);
      ppc_srwi(0, 0, 5);
      set_t(0);
      break;
   case KRK_sett:
      LDX(9, OFF_SR);
      ppc_ori(9, 9, 1);
      STX(9, OFF_SR);
      break;
   case KRK_clrt:
      LDX(9, OFF_SR);
      ppc_rlwinm(9, 9, 0, 0, 30);
      STX(9, OFF_SR);
      break;
   case KRK_movt:
      LDX(9, OFF_SR);
      ppc_rlwinm(3, 9, 0, 31, 31);
      ST(3, n);
      break;
   case KRK_stcsr:
      LDX(3, OFF_SR);
      ppc_andi(3, 3, 0x3F3);
      ST(3, n);
      break;
   case KRK_stcgbr:  t = OFF_GBR;  goto st_reg;
   case KRK_stcvbr:  t = OFF_VBR;  goto st_reg;
   case KRK_stsmach: t = OFF_MACH; goto st_reg;
   case KRK_stsmacl: t = OFF_MACL; goto st_reg;
   case KRK_stspr:   t = OFF_PR;
   st_reg:
      LDX(3, t);
      ST(3, n);
      break;
   case KRK_ldcgbr:  t = OFF_GBR;  goto ld_reg;
   case KRK_ldcvbr:  t = OFF_VBR;  goto ld_reg;
   case KRK_ldsmach: t = OFF_MACH; goto ld_reg;
   case KRK_ldsmacl: t = OFF_MACL;
   ld_reg:
      LD(3, n);   /* ldc/lds Rm,...: the register is in bits 8-11 */
      STX(3, t);
      break;
   case KRK_ldspr:   /* lds Rm,PR: Rm in bits 8-11 */
      emit_depth_inc();
      LD(3, n);
      STX(3, OFF_PR);
      break;
   case KRK_ldsmpr:  /* lds.l @Rm+,PR */
      emit_depth_inc();
      LD(4, n);
      emit_load(4);
      STX(3, OFF_PR);
      LD(5, n);
      ppc_addi(5, 5, 4);
      ST(5, n);
      break;
   case KRK_addc: case KRK_subc: case KRK_negc:
      // addc: tmp1 = Rn + Rm, Rn = tmp1 + T, T = Rn(old) > tmp1 || tmp1 > Rn
      // subc: tmp1 = Rn - Rm, Rn = tmp1 - T, T = Rn(old) < tmp1 || tmp1 < Rn
      // negc: tmp = 0 - Rm,   Rn = tmp - T,  T = 0 < tmp || tmp < Rn
      LD(4, m);
      LDX(9, OFF_SR);
      ppc_rlwinm(6, 9, 0, 31, 31);
      if (k == KRK_negc)
      {
         ppc_neg(5, 4);
         ppc_subf(7, 6, 5);
         ST(7, n);
         ppc_cntlzw(0, 5);
         ppc_srwi(0, 0, 5);
         ppc_xori(0, 0, 1);
         ppc_cmplw(5, 7);
         cr0_bit(8, 0);
      }
      else
      {
         LD(3, n);
         if (k == KRK_addc)
         {
            ppc_add(5, 3, 4);
            ppc_add(7, 5, 6);
         }
         else
         {
            ppc_subf(5, 4, 3);
            ppc_subf(7, 6, 5);
         }
         ST(7, n);
         ppc_cmplw(3, 5);
         cr0_bit(0, k == KRK_addc ? 1 : 0);
         ppc_cmplw(5, 7);
         cr0_bit(8, k == KRK_addc ? 1 : 0);
      }
      ppc_or(0, 0, 8);
      ppc_rlwimi(9, 0, 0, 31, 31);
      STX(9, OFF_SR);
      break;
   case KRK_div0u:   /* M = Q = T = 0 */
      LDX(9, OFF_SR);
      ppc_li(0, -0x302);   /* ~0x301 */
      ppc_and(9, 9, 0);
      STX(9, OFF_SR);
      break;
   case KRK_div0s:   /* Q = Rn >> 31, M = Rm >> 31, T = M != Q */
      LD(3, n);
      LD(4, m);
      LDX(9, OFF_SR);
      ppc_srwi(5, 3, 31);
      ppc_srwi(6, 4, 31);
      ppc_xor(7, 5, 6);
      ppc_rlwimi(9, 5, 8, 23, 23);
      ppc_rlwimi(9, 6, 9, 22, 22);
      ppc_rlwimi(9, 7, 0, 31, 31);
      STX(9, OFF_SR);
      break;
   case KRK_div1:
   {
      // SH2div1 without its switches: Rn = Rn << 1 | T, then Rn -= Rm when the old Q equals M, else Rn += Rm
      // (Rm read after the shift: Rm is Rn when m == n); tmp1 = the borrow or the carry; with q0 the bit shifted
      // out, Q = q0 ^ tmp1 ^ M and T = !(q0 ^ tmp1)
      int s1, s2;
      LD(3, n);
      LDX(9, OFF_SR);
      if (m != n)
         LD(4, m);
      ppc_srwi(5, 3, 31);
      ppc_rlwinm(6, 9, 0, 31, 31);
      ppc_slwi(3, 3, 1);
      ppc_or(3, 3, 6);
      if (m == n)
         ppc_mr(4, 3);
      ppc_rlwinm(7, 9, 24, 31, 31);   /* old Q */
      ppc_rlwinm(8, 9, 23, 31, 31);   /* M */
      ppc_cmplw(7, 8);
      s1 = bc_fwd(BO_FALSE, BI_CR0_EQ);
      ppc_subf(10, 4, 3);
      ppc_cmplw(10, 3);
      cr0_bit(11, 1);                 /* borrow: the result above the minuend */
      s2 = b_fwd();
      patch(s1, J.P);
      ppc_add(10, 3, 4);
      ppc_cmplw(10, 3);
      cr0_bit(11, 0);                 /* carry: the result below an operand */
      patch(s2, J.P);
      ST(10, n);
      ppc_xor(0, 5, 11);
      ppc_xor(12, 0, 8);              /* Q */
      ppc_xori(0, 0, 1);              /* T */
      ppc_rlwimi(9, 12, 8, 23, 23);
      ppc_rlwimi(9, 0, 0, 31, 31);
      STX(9, OFF_SR);
      break;
   }
   case KRK_clrmac:
      ppc_li(3, 0);
      STX(3, OFF_MACH);
      STX(3, OFF_MACL);
      break;
   case KRK_mull:
      LD(3, n); LD(4, m);
      ppc_mullw(3, 3, 4);
      STX(3, OFF_MACL);
      c = 2;
      break;
   case KRK_muls: case KRK_mulu:
      LD(3, n); LD(4, m);
      if (k == KRK_muls)
      {
         ppc_extsh(3, 3);
         ppc_extsh(4, 4);
      }
      else
      {
         ppc_rlwinm(3, 3, 0, 16, 31);
         ppc_rlwinm(4, 4, 0, 16, 31);
      }
      ppc_mullw(3, 3, 4);
      STX(3, OFF_MACL);
      break;
   case KRK_dmulu: case KRK_dmuls:
      LD(3, n); LD(4, m);
      if (k == KRK_dmulu)
         ppc_mulhwux(5, 3, 4, 0);
      else
         ppc_mulhwx(5, 3, 4, 0);
      ppc_mullw(6, 3, 4);
      STX(5, OFF_MACH);
      STX(6, OFF_MACL);
      c = 2;
      break;
   case KRK_macl: case KRK_macw:
      if (!krppc_native_mac)
         return 0;
      emit_mac(k == KRK_macl ? 4 : 2, n, m);
      c = 3;
      break;

   // loads
   case KRK_movbl: size = 1; goto ld_rm;
   case KRK_movwl: size = 2; goto ld_rm;
   case KRK_movll:
   ld_rm:
      LD(4, m);
      emit_load(size);
      ST(3, n);
      break;
   case KRK_movbl0: size = 1; goto ld_r0;
   case KRK_movwl0: size = 2; goto ld_r0;
   case KRK_movll0:
   ld_r0:
      LD(4, m); LD(5, 0);
      ppc_add(4, 4, 5);
      emit_load(size);
      ST(3, n);
      break;
   case KRK_movbl4:
      LD(4, m);
      ppc_addi(4, 4, d4);
      emit_load(1);
      ST(3, 0);
      break;
   case KRK_movwl4:
      LD(4, m);
      ppc_addi(4, 4, d4 * 2);
      emit_load(2);
      ST(3, 0);
      break;
   case KRK_movll4:
      LD(4, m);
      ppc_addi(4, 4, d4 * 4);
      emit_load(4);
      ST(3, n);
      break;
   case KRK_movblg: size = 1; goto ld_gbr;
   case KRK_movwlg: size = 2; goto ld_gbr;
   case KRK_movllg:
   ld_gbr:
      LDX(4, OFF_GBR);
      ppc_addi(4, 4, imm * size);
      emit_load(size);
      ST(3, 0);
      break;
   case KRK_movbp: size = 1; goto ld_inc;
   case KRK_movwp: size = 2; goto ld_inc;
   case KRK_movlp:
   ld_inc:
      LD(4, m);
      emit_load(size);
      ST(3, n);
      if (n != m)
      {
         LD(5, m);
         ppc_addi(5, 5, size);
         ST(5, m);
      }
      break;
   case KRK_movli:
      li32(4, ((pc + 4) & 0xFFFFFFFC) + (imm << 2));
      emit_load(4);
      ST(3, n);
      break;
   case KRK_movwi:
      li32(4, pc + (imm << 1) + 4);
      emit_load(2);
      ST(3, n);
      break;
   case KRK_ldsmmach: t = OFF_MACH; goto ld_pop;
   case KRK_ldsmmacl: t = OFF_MACL; goto ld_pop;
   case KRK_ldcmgbr:  t = OFF_GBR; c = 3; goto ld_pop;
   case KRK_ldcmvbr:  t = OFF_VBR; c = 3;
   ld_pop:   /* the register is in bits 8-11 */
      LD(4, n);
      emit_load(4);
      STX(3, t);
      LD(5, n);
      ppc_addi(5, 5, 4);
      ST(5, n);
      break;

   // stores
   case KRK_movbs: size = 1; goto st_rn;
   case KRK_movws: size = 2; goto st_rn;
   case KRK_movls:
   st_rn:
      LD(4, n); LD(5, m);
      emit_store(size);
      break;
   case KRK_movbs0: size = 1; goto st_r0;
   case KRK_movws0: size = 2; goto st_r0;
   case KRK_movls0:
   st_r0:
      LD(4, n); LD(5, 0);
      ppc_add(4, 4, 5);
      LD(5, m);
      emit_store(size);
      break;
   case KRK_movbs4:   /* mov.b R0,@(disp,Rn): Rn in bits 4-7 */
      LD(4, m);
      ppc_addi(4, 4, d4);
      LD(5, 0);
      emit_store(1);
      break;
   case KRK_movws4:
      LD(4, m);
      ppc_addi(4, 4, d4 * 2);
      LD(5, 0);
      emit_store(2);
      break;
   case KRK_movls4:   /* mov.l Rm,@(disp,Rn) */
      LD(4, n);
      ppc_addi(4, 4, d4 * 4);
      LD(5, m);
      emit_store(4);
      break;
   case KRK_movbsg: size = 1; goto st_gbr;
   case KRK_movwsg: size = 2; goto st_gbr;
   case KRK_movlsg:
   st_gbr:
      LDX(4, OFF_GBR);
      ppc_addi(4, 4, imm * size);
      LD(5, 0);
      emit_store(size);
      break;
   case KRK_movbm: size = 1; goto st_dec;
   case KRK_movwm: size = 2; goto st_dec;
   case KRK_movlm:
   st_dec:   /* the store comes first, then Rn changes (the value is Rm before, also when m == n) */
      LD(5, m); LD(4, n);
      ppc_addi(4, 4, -size);
      emit_store(size);
      LD(4, n);
      ppc_addi(4, 4, -size);
      ST(4, n);
      break;
   case KRK_stsmmach: t = OFF_MACH; goto st_push;
   case KRK_stsmmacl: t = OFF_MACL; goto st_push;
   case KRK_stsmpr:   t = OFF_PR;   goto st_push;
   case KRK_stcmgbr:  t = OFF_GBR; c = 2; goto st_push;
   case KRK_stcmsr:   t = OFF_SR;  c = 2; goto st_push;
   case KRK_stcmvbr:  t = OFF_VBR; c = 2;
   st_push:   /* Rn changes first, then the store */
      LD(4, n);
      ppc_addi(4, 4, -4);
      ST(4, n);
      LDX(5, t);
      emit_store(4);
      break;
   default:
      return 0;
   }
   return c;
}

/* handlers that touch nothing but registers and always step PC by 2: no PC, dead or doNotInterrupt tests
   are needed after their call */
int pure_kind(int k)
{
   switch (k)
   {
   case KRK_addc: case KRK_addv: case KRK_cmpstr: case KRK_div0s: case KRK_div0u: case KRK_div1:
   case KRK_negc: case KRK_subc: case KRK_subv:
      return 1;
   }
   return 0;
}
