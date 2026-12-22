/*  Wii U port of Kronos: native instructions of the SH-2 to PowerPC recompiler (krppc.c). The PowerPC sequence of
    each SH-2 instruction kind compiled inline (emit_native: data moves, arithmetic, logic, shifts, compares, the
    T bit, control and system registers, loads and stores through krppc_mem.c), mac.l / mac.w (emit_mac), and
    which handlers set doNotInterrupt or touch nothing but registers.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

#include "krppc_int.h"

//////////////////////////////////////////////////////////////////////////////
// Native instructions. They work on the context; T is bit 0 of SR in memory.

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
void emit_depth_inc(void)
{
   int s, z, v;

   z = get_x(X0, OFF_IRA);
   ppc_cmpwi(z, 0);
   rput(z);
   s = bc_fwd(BO_TRUE, BI_CR0_EQ);
   v = rget(XV);
   ppc_lha(v, RCTX, OFF_BDEPTH);
   ppc_addi(v, v, 1);
   ppc_sth(v, RCTX, OFF_BDEPTH);
   rput(v);
   patch(s, J.P);
}

/* Rn += by, after a load through it */
static void step_r(int n, int by)
{
   const int b = get_r(XB, n);
   ppc_addi(b, b, by);
   put_r(b, n);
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
   int s1, s2, a, v, l, h, sr, p, q, t, u;

   get_r(XA, n);
   v = emit_load(size);
   ppc_stw(v, 1, FRAME_T2);
   rput(v);
   step_r(n, size);
   get_r(XA, m);
   J.abus_known = 0;
   v = emit_load(size);
   J.cold[J.abus_src].second = 1;
   step_r(m, size);
   a = rget(XA);
   ppc_lwz(a, 1, FRAME_T2);
   l = get_x(X8, OFF_MACL);
   h = get_x(X9, OFF_MACH);
   sr = load_s(X10);
   p = rget(XC);
   ppc_mullw(p, v, a);                         /* the product: q:p */
   q = rget(X7);
   t = rget(X11);
   u = rget(XF);
   if (size == 4)
   {
      ppc_mulhwx(q, v, a, 0);
      ppc_addcx(l, l, p, 0, 0);
      ppc_addex(h, h, q, 0, 0);
      test_s(sr);
      s1 = bc_fwd(BO_TRUE, BI_CR0_EQ);         /* S = 0 */
      ppc_srawi(t, h, 15);
      ppc_addi(t, t, 1);
      ppc_cmplwi(t, 1);
      s2 = bc_fwd(BO_FALSE, BI_CR0_GT);        /* within 48 bits */
      ppc_srawi(u, q, 31);
      ppc_nor(l, u, u);
      ppc_xori(h, u, 0x7FFF);
      patch(s1, J.P);
      patch(s2, J.P);
   }
   else
   {
      test_s(sr);
      s1 = bc_fwd(BO_TRUE, BI_CR0_EQ);         /* S = 0 */
      ppc_add(t, l, p);
      ppc_xor(u, l, t);
      ppc_xor(q, p, t);
      ppc_and_(u, u, q);                       /* LT: signed overflow */
      ppc_mr(l, t);
      s2 = bc_fwd(BO_FALSE, BI_CR0_LT);
      ppc_srawi(q, p, 31);
      ppc_xoris(l, q, 0x7FFF);
      ppc_xori(l, l, 0xFFFF);
      patch(s2, J.P);
      s2 = b_fwd();
      patch(s1, J.P);
      ppc_srawi(q, p, 31);
      ppc_addcx(l, l, p, 0, 0);
      ppc_addex(h, h, q, 0, 0);
      patch(s2, J.P);
   }
   rput3(v, a, sr);
   rput2(p, q);
   rput2(t, u);
   put_x(l, OFF_MACL);
   put_x(h, OFF_MACH);
}

/* d = bit b (0 LT, 1 GT, 2 EQ) of cr0 */
static void cr0_bit(int d, int b)
{
   ppc_mfcr(d);
   ppc_rlwinm(d, d, b + 1, 31, 31);
}

/* T = (h == 0); gives h back */
static void set_t_zero(int h)
{
   const int z = h == X0 ? h : rget(X0);
   ppc_cntlzw(z, h);
   ppc_srwi(z, z, 5);
   if (h != z)
      rput(h);
   set_t(z);
}

/* emit_native by groups of kinds: each returns the cycles the handler counts, 0 when the kind is left to the handler
   (nothing emitted), -1 when k is not one of its kinds */

/* moves, arithmetic and logic */
static int ops_move(int k, u32 insn, u32 pc)
{
   const int n = (insn >> 8) & 15, m = (insn >> 4) & 15, imm = insn & 0xFF;
   int v, a;

   switch (k)
   {
   case KRK_nop:
      break;
   case KRK_mov:
      v = get_r(XV, m);
      put_r(v, n);
      break;
   case KRK_movi:
      v = rget(XV);
      ppc_li(v, (s8)imm);
      put_r(v, n);
      break;
   case KRK_mova:
      v = rget(XV);
      li32(v, ((pc + 4) & 0xFFFFFFFC) + (imm << 2));
      put_r(v, 0);
      break;
   case KRK_add: case KRK_sub: case KRK_y_and: case KRK_y_or: case KRK_y_xor:
      v = get_r(XV, n);
      a = get_r(XA, m);
      switch (k)
      {
      case KRK_add:   ppc_add(v, v, a); break;
      case KRK_sub:   ppc_subf(v, a, v); break;
      case KRK_y_and: ppc_and(v, v, a); break;
      case KRK_y_or:  ppc_or(v, v, a); break;
      default:        ppc_xor(v, v, a); break;
      }
      rput(a);
      put_r(v, n);
      break;
   case KRK_addi:
      v = get_r(XV, n);
      ppc_addi(v, v, (s8)imm);
      put_r(v, n);
      break;
   case KRK_andi:
      v = get_r(XV, 0);
      ppc_andi(v, v, imm);
      put_r(v, 0);
      break;
   case KRK_ori:
      v = get_r(XV, 0);
      ppc_ori(v, v, imm);
      put_r(v, 0);
      break;
   case KRK_xori:
      v = get_r(XV, 0);
      ppc_xori(v, v, imm);
      put_r(v, 0);
      break;
   default:
      return -1;
   }
   return 1;
}

/* not, neg, extensions, swaps, xtrct */
static int ops_unary(int k, u32 insn, u32 pc)
{
   const int n = (insn >> 8) & 15, m = (insn >> 4) & 15;
   int v, a, b;

   switch (k)
   {
   case KRK_y_not:
      v = get_r(XV, m);
      ppc_nor(v, v, v);
      put_r(v, n);
      break;
   case KRK_neg:
      v = get_r(XV, m);
      ppc_neg(v, v);
      put_r(v, n);
      break;
   case KRK_extsb:
      v = get_r(XV, m);
      ppc_extsb(v, v);
      put_r(v, n);
      break;
   case KRK_extsw:
      v = get_r(XV, m);
      ppc_extsh(v, v);
      put_r(v, n);
      break;
   case KRK_extub:
      v = get_r(XV, m);
      ppc_rlwinm(v, v, 0, 24, 31);
      put_r(v, n);
      break;
   case KRK_extuw:
      v = get_r(XV, m);
      ppc_rlwinm(v, v, 0, 16, 31);
      put_r(v, n);
      break;
   case KRK_swapb:
      a = get_r(XA, m);
      v = rget(XV);
      ppc_rlwinm(v, a, 0, 0, 15);
      ppc_rlwimi(v, a, 8, 16, 23);
      ppc_rlwimi(v, a, 24, 24, 31);
      rput(a);
      put_r(v, n);
      break;
   case KRK_swapw:
      v = get_r(XV, m);
      ppc_rotlwi(v, v, 16);
      put_r(v, n);
      break;
   case KRK_xtrct:
      a = get_r(XA, n);
      b = get_r(XB, m);
      v = rget(XV);
      ppc_srwi(v, a, 16);
      ppc_rlwimi(v, b, 16, 0, 15);
      rput2(a, b);
      put_r(v, n);
      break;
   default:
      return -1;
   }
   return 1;
}

/* shifts and rotates */
static int ops_shift(int k, u32 insn, u32 pc)
{
   const int n = (insn >> 8) & 15;
   int t, v, z;

   switch (k)
   {
   case KRK_shll2: case KRK_shll8: case KRK_shll16:
      t = k == KRK_shll2 ? 2 : k == KRK_shll8 ? 8 : 16;
      v = get_r(XV, n);
      ppc_slwi(v, v, t);
      put_r(v, n);
      break;
   case KRK_shlr2: case KRK_shlr8: case KRK_shlr16:
      t = k == KRK_shlr2 ? 2 : k == KRK_shlr8 ? 8 : 16;
      v = get_r(XV, n);
      ppc_srwi(v, v, t);
      put_r(v, n);
      break;
   case KRK_shll: case KRK_shal:
      v = get_r(XV, n);
      z = rget(X0);
      ppc_srwi(z, v, 31);
      ppc_slwi(v, v, 1);
      put_r(v, n);
      set_t(z);
      break;
   case KRK_shlr: case KRK_shar:
      v = get_r(XV, n);
      z = rget(X0);
      ppc_rlwinm(z, v, 0, 31, 31);
      if (k == KRK_shlr)
         ppc_srwi(v, v, 1);
      else
         ppc_srawi(v, v, 1);
      put_r(v, n);
      set_t(z);
      break;
   case KRK_rotl:
      v = get_r(XV, n);
      ppc_rotlwi(v, v, 1);
      ST(v, n);
      z = rget(X0);
      ppc_rlwinm(z, v, 0, 31, 31);
      rput(v);
      set_t(z);
      break;
   case KRK_rotr:
      v = get_r(XV, n);
      z = rget(X0);
      ppc_rlwinm(z, v, 0, 31, 31);
      ppc_rotlwi(v, v, 31);
      put_r(v, n);
      set_t(z);
      break;
   case KRK_rotcl:
      v = get_r(XV, n);
      load_t();
      z = rget(X0);
      ppc_srwi(z, v, 31);
      ppc_slwi(v, v, 1);
      ins_t(v, 31);
      put_r(v, n);
      set_t(z);
      break;
   case KRK_rotcr:
      v = get_r(XV, n);
      load_t();
      z = rget(X0);
      ppc_rlwinm(z, v, 0, 31, 31);
      ppc_srwi(v, v, 1);
      ins_t(v, 0);
      put_r(v, n);
      set_t(z);
      break;
   default:
      return -1;
   }
   return 1;
}

/* compares, tests, T */
static int ops_cmp(int k, u32 insn, u32 pc)
{
   const int n = (insn >> 8) & 15, m = (insn >> 4) & 15, imm = insn & 0xFF;
   int v, a, z;

   switch (k)
   {
   case KRK_dt:
      v = get_r(XV, n);
      ppc_addi(v, v, -1);
      ST(v, n);
      set_t_zero(v);
      break;
   case KRK_cmpeq:
      v = get_r(XV, n);
      a = get_r(XA, m);
      z = rget(X0);
      ppc_xor(z, v, a);
      rput2(v, a);
      set_t_zero(z);
      break;
   case KRK_cmpim:
      v = get_r(XV, 0);
      z = rget(X0);
      ppc_addi(z, v, -(s32)(s8)imm);
      rput(v);
      set_t_zero(z);
      break;
   case KRK_cmpge: case KRK_cmpgt: case KRK_cmphs: case KRK_cmphi:
      v = get_r(XV, n);
      a = get_r(XA, m);
      if (k == KRK_cmpge || k == KRK_cmpgt)
         ppc_cmpw(v, a);
      else
         ppc_cmplw(v, a);
      rput2(v, a);
      z = rget(X0);
      if (k == KRK_cmpgt || k == KRK_cmphi)
         cr0_bit(z, 1);                  /* GT */
      else
      {
         cr0_bit(z, 0);                  /* not LT */
         ppc_xori(z, z, 1);
      }
      set_t(z);
      break;
   case KRK_cmppz:
      v = get_r(XV, n);
      z = rget(X0);
      ppc_srwi(z, v, 31);
      ppc_xori(z, z, 1);
      rput(v);
      set_t(z);
      break;
   case KRK_cmppl:
      v = get_r(XV, n);
      z = rget(X0);
      ppc_neg(z, v);
      ppc_andc(z, z, v);
      ppc_srwi(z, z, 31);
      rput(v);
      set_t(z);
      break;
   case KRK_tst:
      v = get_r(XV, n);
      a = get_r(XA, m);
      z = rget(X0);
      ppc_and(z, v, a);
      rput2(v, a);
      set_t_zero(z);
      break;
   case KRK_tsti:
      v = get_r(XV, 0);
      z = rget(X0);
      ppc_andi(z, v, imm);
      rput(v);
      set_t_zero(z);
      break;
   case KRK_sett:
      set_t_const(1);
      break;
   case KRK_clrt:
      set_t_const(0);
      break;
   case KRK_movt:
      put_r(get_t(XV), n);
      break;
   default:
      return -1;
   }
   return 1;
}

/* the control and system registers to and from a general register */
static int ops_sysreg(int k, u32 insn, u32 pc)
{
   const int n = (insn >> 8) & 15;
   int t, v;

   switch (k)
   {
   case KRK_stcsr:
      v = get_sr(XV);
      ppc_andi(v, v, 0x3F3);
      put_r(v, n);
      break;
   case KRK_stcgbr:  t = OFF_GBR;  goto st_reg;
   case KRK_stcvbr:  t = OFF_VBR;  goto st_reg;
   case KRK_stsmach: t = OFF_MACH; goto st_reg;
   case KRK_stsmacl: t = OFF_MACL; goto st_reg;
   case KRK_stspr:   t = OFF_PR;
   st_reg:
      v = get_x(XV, t);
      put_r(v, n);
      break;
   case KRK_ldcgbr:  t = OFF_GBR;  goto ld_reg;
   case KRK_ldcvbr:  t = OFF_VBR;  goto ld_reg;
   case KRK_ldsmach: t = OFF_MACH; goto ld_reg;
   case KRK_ldsmacl: t = OFF_MACL;
   ld_reg:
      v = get_r(XV, n);   /* ldc/lds Rm,...: the register is in bits 8-11 */
      put_x(v, t);
      break;
   case KRK_ldspr:   /* lds Rm,PR: Rm in bits 8-11 */
      emit_depth_inc();
      v = get_r(XV, n);
      put_x(v, OFF_PR);
      break;
   default:
      return -1;
   }
   return 1;
}

/* addc, subc, negc */
static int ops_carry(int k, u32 insn, u32 pc)
{
   const int n = (insn >> 8) & 15, m = (insn >> 4) & 15;
   int v, a, z;

   switch (k)
   {
   case KRK_addc: case KRK_subc: case KRK_negc:
   {
      // addc: tmp1 = Rn + Rm, Rn = tmp1 + T, T = Rn(old) > tmp1 || tmp1 > Rn
      // subc: tmp1 = Rn - Rm, Rn = tmp1 - T, T = Rn(old) < tmp1 || tmp1 < Rn
      // negc: tmp = 0 - Rm,   Rn = tmp - T,  T = 0 < tmp || tmp < Rn
      int told, tmp, res, c2;
      a = get_r(XA, m);
      told = get_t(XC);
      tmp = rget(XB);
      res = rget(X7);
      z = rget(X0);
      c2 = rget(X8);
      if (k == KRK_negc)
      {
         ppc_neg(tmp, a);
         ppc_subf(res, told, tmp);
         ST(res, n);
         ppc_cntlzw(z, tmp);
         ppc_srwi(z, z, 5);
         ppc_xori(z, z, 1);
         ppc_cmplw(tmp, res);
         cr0_bit(c2, 0);
      }
      else
      {
         v = get_r(XV, n);
         if (k == KRK_addc)
         {
            ppc_add(tmp, v, a);
            ppc_add(res, tmp, told);
         }
         else
         {
            ppc_subf(tmp, a, v);
            ppc_subf(res, told, tmp);
         }
         ST(res, n);
         ppc_cmplw(v, tmp);
         rput(v);
         cr0_bit(z, k == KRK_addc ? 1 : 0);
         ppc_cmplw(tmp, res);
         cr0_bit(c2, k == KRK_addc ? 1 : 0);
      }
      ppc_or(z, z, c2);
      rput2(told, c2);
      rput3(a, tmp, res);
      set_t(z);
      break;
   }
   default:
      return -1;
   }
   return 1;
}

/* div0u, div0s, div1 */
static int ops_div(int k, u32 insn, u32 pc)
{
   const int n = (insn >> 8) & 15, m = (insn >> 4) & 15;
   int v, a, z;

   switch (k)
   {
   case KRK_div0u:   /* M = Q = T = 0 */
      clear_qmt();
      break;
   case KRK_div0s:   /* Q = Rn >> 31, M = Rm >> 31, T = M != Q */
   {
      int q, mm, x;
      v = get_r(XV, n);
      a = get_r(XA, m);
      load_t();
      q = rget(XB);
      mm = rget(XC);
      x = rget(X7);
      ppc_srwi(q, v, 31);
      ppc_srwi(mm, a, 31);
      ppc_xor(x, q, mm);
      rput2(v, a);
      set_qmt(q, mm, x);
      break;
   }
   case KRK_div1:
   {
      // SH2div1 without its switches: Rn = Rn << 1 | T, then Rn -= Rm when the old Q equals M, else Rn += Rm
      // (Rm read after the shift: Rm is Rn when m == n); tmp1 = the borrow or the carry; with q0 the bit shifted
      // out, Q = q0 ^ tmp1 ^ M and T = !(q0 ^ tmp1)
      int s1, s2, q0, told, qold, mm, res, tmp1, q;
      v = get_r(XV, n);
      load_t();
      a = rget(XA);
      if (m != n)
         LD(a, m);
      q0 = rget(XB);
      ppc_srwi(q0, v, 31);
      told = get_t(XC);
      ppc_slwi(v, v, 1);
      ppc_or(v, v, told);
      rput(told);
      if (m == n)
         ppc_mr(a, v);
      qold = get_q(X7);
      mm = get_m(X8);
      ppc_cmplw(qold, mm);
      rput(qold);
      s1 = bc_fwd(BO_FALSE, BI_CR0_EQ);
      res = rget(X10);
      tmp1 = rget(X11);
      ppc_subf(res, a, v);
      ppc_cmplw(res, v);
      cr0_bit(tmp1, 1);               /* borrow: the result above the minuend */
      s2 = b_fwd();
      patch(s1, J.P);
      ppc_add(res, v, a);
      ppc_cmplw(res, v);
      cr0_bit(tmp1, 0);               /* carry: the result below an operand */
      patch(s2, J.P);
      rput2(v, a);
      put_r(res, n);
      z = rget(X0);
      q = rget(XF);
      ppc_xor(z, q0, tmp1);
      ppc_xor(q, z, mm);              /* Q */
      ppc_xori(z, z, 1);              /* T */
      rput3(q0, mm, tmp1);
      set_qmt(q, -1, z);
      break;
   }
   default:
      return -1;
   }
   return 1;
}

/* MAC and the multiplies */
static int ops_mul(int k, u32 insn, u32 pc)
{
   const int n = (insn >> 8) & 15, m = (insn >> 4) & 15;
   int c = 1, v, a;

   switch (k)
   {
   case KRK_clrmac:
      v = rget(XV);
      ppc_li(v, 0);
      STX(v, OFF_MACH);
      put_x(v, OFF_MACL);
      break;
   case KRK_mull:
      v = get_r(XV, n);
      a = get_r(XA, m);
      ppc_mullw(v, v, a);
      rput(a);
      put_x(v, OFF_MACL);
      c = 2;
      break;
   case KRK_muls: case KRK_mulu:
      v = get_r(XV, n);
      a = get_r(XA, m);
      if (k == KRK_muls)
      {
         ppc_extsh(v, v);
         ppc_extsh(a, a);
      }
      else
      {
         ppc_rlwinm(v, v, 0, 16, 31);
         ppc_rlwinm(a, a, 0, 16, 31);
      }
      ppc_mullw(v, v, a);
      rput(a);
      put_x(v, OFF_MACL);
      break;
   case KRK_dmulu: case KRK_dmuls:
   {
      int h, l;
      v = get_r(XV, n);
      a = get_r(XA, m);
      h = rget(XB);
      l = rget(XC);
      if (k == KRK_dmulu)
         ppc_mulhwux(h, v, a, 0);
      else
         ppc_mulhwx(h, v, a, 0);
      ppc_mullw(l, v, a);
      rput2(v, a);
      put_x(h, OFF_MACH);
      put_x(l, OFF_MACL);
      c = 2;
      break;
   }
   case KRK_macl: case KRK_macw:
      if (!krppc_native_mac)
         return 0;
      emit_mac(k == KRK_macl ? 4 : 2, n, m);
      c = 3;
      break;
   default:
      return -1;
   }
   return c;
}

/* loads */
static int ops_load(int k, u32 insn, u32 pc)
{
   const int n = (insn >> 8) & 15, m = (insn >> 4) & 15, imm = insn & 0xFF, d4 = insn & 15;
   int c = 1, t, size = 4, a, b;

   switch (k)
   {
   // loads: the address in XA, emit_load takes it and returns the value's register
   case KRK_movbl: size = 1; goto ld_rm;
   case KRK_movwl: size = 2; goto ld_rm;
   case KRK_movll:
   ld_rm:
      get_r(XA, m);
      put_r(emit_load(size), n);
      break;
   case KRK_movbl0: size = 1; goto ld_r0;
   case KRK_movwl0: size = 2; goto ld_r0;
   case KRK_movll0:
   ld_r0:
      a = get_r(XA, m);
      b = get_r(XB, 0);
      ppc_add(a, a, b);
      rput(b);
      put_r(emit_load(size), n);
      break;
   case KRK_movbl4:
      a = get_r(XA, m);
      ppc_addi(a, a, d4);
      put_r(emit_load(1), 0);
      break;
   case KRK_movwl4:
      a = get_r(XA, m);
      ppc_addi(a, a, d4 * 2);
      put_r(emit_load(2), 0);
      break;
   case KRK_movll4:
      a = get_r(XA, m);
      ppc_addi(a, a, d4 * 4);
      put_r(emit_load(4), n);
      break;
   case KRK_movblg: size = 1; goto ld_gbr;
   case KRK_movwlg: size = 2; goto ld_gbr;
   case KRK_movllg:
   ld_gbr:
      a = get_x(XA, OFF_GBR);
      ppc_addi(a, a, imm * size);
      put_r(emit_load(size), 0);
      break;
   case KRK_movbp: size = 1; goto ld_inc;
   case KRK_movwp: size = 2; goto ld_inc;
   case KRK_movlp:
   ld_inc:
      get_r(XA, m);
      put_r(emit_load(size), n);
      if (n != m)
         step_r(m, size);
      break;
   case KRK_movli:
      a = rget(XA);
      li32(a, ((pc + 4) & 0xFFFFFFFC) + (imm << 2));
      put_r(emit_load(4), n);
      break;
   case KRK_movwi:
      a = rget(XA);
      li32(a, pc + (imm << 1) + 4);
      put_r(emit_load(2), n);
      break;
   case KRK_ldsmpr:  /* lds.l @Rm+,PR */
      emit_depth_inc();
      t = OFF_PR;
      goto ld_pop;
   case KRK_ldsmmach: t = OFF_MACH; goto ld_pop;
   case KRK_ldsmmacl: t = OFF_MACL; goto ld_pop;
   case KRK_ldcmgbr:  t = OFF_GBR; c = 3; goto ld_pop;
   case KRK_ldcmvbr:  t = OFF_VBR; c = 3;
   ld_pop:   /* the register is in bits 8-11 */
      get_r(XA, n);
      put_x(emit_load(4), t);
      step_r(n, 4);
      break;

   default:
      return -1;
   }
   return c;
}

/* stores */
static int ops_store(int k, u32 insn, u32 pc)
{
   const int n = (insn >> 8) & 15, m = (insn >> 4) & 15, imm = insn & 0xFF, d4 = insn & 15;
   int c = 1, t, size = 4, a, b;

   switch (k)
   {
   // stores: the address in XA, the value in XB; emit_store takes both
   case KRK_movbs: size = 1; goto st_rn;
   case KRK_movws: size = 2; goto st_rn;
   case KRK_movls:
   st_rn:
      get_r(XA, n);
      get_r(XB, m);
      emit_store(size);
      break;
   case KRK_movbs0: size = 1; goto st_r0;
   case KRK_movws0: size = 2; goto st_r0;
   case KRK_movls0:
   st_r0:
      a = get_r(XA, n);
      b = get_r(XB, 0);
      ppc_add(a, a, b);
      LD(b, m);
      emit_store(size);
      break;
   case KRK_movbs4:   /* mov.b R0,@(disp,Rn): Rn in bits 4-7 */
      a = get_r(XA, m);
      ppc_addi(a, a, d4);
      get_r(XB, 0);
      emit_store(1);
      break;
   case KRK_movws4:
      a = get_r(XA, m);
      ppc_addi(a, a, d4 * 2);
      get_r(XB, 0);
      emit_store(2);
      break;
   case KRK_movls4:   /* mov.l Rm,@(disp,Rn) */
      a = get_r(XA, n);
      ppc_addi(a, a, d4 * 4);
      get_r(XB, m);
      emit_store(4);
      break;
   case KRK_movbsg: size = 1; goto st_gbr;
   case KRK_movwsg: size = 2; goto st_gbr;
   case KRK_movlsg:
   st_gbr:
      a = get_x(XA, OFF_GBR);
      ppc_addi(a, a, imm * size);
      get_r(XB, 0);
      emit_store(size);
      break;
   case KRK_movbm: size = 1; goto st_dec;
   case KRK_movwm: size = 2; goto st_dec;
   case KRK_movlm:
   st_dec:   /* the store comes first, then Rn changes (the value is Rm before, also when m == n) */
      get_r(XB, m);
      a = get_r(XA, n);
      ppc_addi(a, a, -size);
      emit_store(size);
      a = get_r(XA, n);
      ppc_addi(a, a, -size);
      put_r(a, n);
      break;
   case KRK_stsmmach: t = OFF_MACH; goto st_push;
   case KRK_stsmmacl: t = OFF_MACL; goto st_push;
   case KRK_stsmpr:   t = OFF_PR;   goto st_push;
   case KRK_stcmgbr:  t = OFF_GBR; c = 2; goto st_push;
   case KRK_stcmsr:   t = -1;      c = 2; goto st_push;   /* SR: get_sr */
   case KRK_stcmvbr:  t = OFF_VBR; c = 2;
   st_push:   /* Rn changes first, then the store */
      a = get_r(XA, n);
      ppc_addi(a, a, -4);
      ST(a, n);
      if (t < 0)
         get_sr(XB);
      else
         get_x(XB, t);
      emit_store(4);
      break;
   default:
      return -1;
   }
   return c;
}

/* the groups of emit_native in turn */
static int (*const ops_groups[])(int k, u32 insn, u32 pc) = {
   ops_move, ops_unary, ops_shift, ops_cmp, ops_sysreg, ops_carry, ops_div, ops_mul, ops_load, ops_store
};

/* the instruction at pc as PowerPC code; returns the cycles its handler counts, 0 when the kind is left to
   the handler (nothing emitted) */
int emit_native(int k, u32 insn, u32 pc)
{
   unsigned i;

   J.pc = pc;
   J.slow = 0;
   TAG(BODY);
   for (i = 0; i < sizeof(ops_groups) / sizeof(ops_groups[0]); i++)
   {
      const int c = ops_groups[i](k, insn, pc);
      if (c >= 0)
         return c;
   }
   return 0;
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
