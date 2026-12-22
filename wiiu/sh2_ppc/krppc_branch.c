/*  Wii U port of Kronos: branches of the SH-2 to PowerPC recompiler (krppc.c). The last instruction of a block
    when it is a branch (target, PR, cycles, the delay slot fetched and run as SH2delay does, the loop test and
    the link), the out-of-line code of a block (exits, delay slots and memory slow paths: emit_cold), and the
    closed form of pure dt / bf count loops.

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

#include "krppc_int.h"

//////////////////////////////////////////////////////////////////////////////
// Branches (sh2_opcodes.c): the target, PR, the cycles, the delay slot as SH2delay runs it (the word fetched
// again through the memory functions, then its handler with regs.PC = target - 2), then the loop test.

static u32 FASTCALL krppc_delay_fetch(SH2_struct *sh, u32 addr)   /* SH2delay */
{
   sh->isDelayed = addr;
   sh->instruction = krfetchlist[(addr >> 20) & 0xFFF](sh, addr);
   opcodeTable[sh->instruction](sh);
   sh->isDelayed = 0;
   return 0;
}

static void FASTCALL krppc_delay_run(SH2_struct *sh, u32 word, u32 addr)   /* SH2delay after the fetch */
{
   sh->isDelayed = addr;
   sh->instruction = (u16)word;
   opcodeTable[(u16)word](sh);
   sh->isDelayed = 0;
}

static void FASTCALL krppc_rts_tail(SH2_struct *sh)   /* SH2rts after the delay slot */
{
   if (sh->interruptReturnAddress != 0)
   {
      sh->branchDepth--;
      if ((sh->branchDepth < 0) && (SH2Core->updateInterruptReturnHandling != NULL))
         SH2Core->updateInterruptReturnHandling(sh);
   }
}

/* the delay slot word runs natively: Work RAM (the word is compared with memory when it runs), not a block
   end, not PC-relative when the target is a register (regs.PC is then only in memory) */
static int dslot_kind(const krblk *b, int dyn)
{
   const u16 w = b->dslot;
   const int dk = kind[w];
   const int P = J.P, nc = J.ncold, src = J.abus_src, known = J.abus_known;
   int c;

   if (b->end != b->idx + b->n + 1 || (krblk_flags[w] & KRBLK_END))
      return -1;
   if (dyn && (dk == KRK_mova || dk == KRK_movli || dk == KRK_movwi))
      return -1;
   int mir[MIRROR_REGS];
   memcpy(mir, mirror, sizeof(mir));
   c = emit_native(dk, w, 0);   /* a dry run */
   J.P = P;
   J.ncold = nc;
   J.abus_src = src;
   J.abus_known = known;   /* the fetch before the slot still tests the bus flag */
   memcpy(mirror, mir, sizeof(mir));
   return c ? dk : -1;
}

/* the open-row check of one RAM for a constant address */
static void emit_row_const(int low, u32 addr)
{
   const u32 var = A(low ? (void *)&lastLWRamBankCol : (void *)&lastHWRamBankCol);
   const u32 row = low ? (addr >> 11) & 0x1FF : (addr >> 10) & 0x3FF;
   const int f = rget(XF), open = rget(XC), b = rget(XB);
   int s;

   ppc_lis(f, HA16(var));
   ppc_lwz(open, f, LO16(var));
   ppc_cmplwi(open, row);
   s = bc_fwd(BO_TRUE, BI_CR0_EQ);
   ppc_li(b, row);
   ppc_stw(b, f, LO16(var));
   ppc_addi(RCYC, RCYC, low ? 4 : 2);
   patch(s, J.P);
   rput3(f, open, b);
}

/* the halfword at a branch target - 2 as it is now (Work RAM, BIOS); 0x001B (sleep) elsewhere */
static u16 word_at(u32 a)
{
   const u32 hi = (a >> 20) & 0x1FF;   /* 0x0... and the cache-through 0x2... */

   if ((a >> 29) > 1)
      return 0x001B;
   if ((hi & 0x1F0) == 0x060)
      return T2ReadWord(HighWram, a & 0xFFFFF);
   if (hi == 0x002)
      return T2ReadWord(LowWram, a & 0xFFFFF);
   if (hi == 0x000)
      return T2ReadWord(BiosRom, a & 0x7FFFF);
   return 0x001B;
}

/* the shape of a branch kind: cond (1 bt, 2 bf), a delay slot, the target in a register (dyn), a call (PR), rts, and the
   target when it is fixed; 0 when k is not a branch */
typedef struct { int cond, delay, dyn, call, rts; u32 tgt; } branch_shape;

static int branch_shape_of(int k, u32 insn, u32 pc, branch_shape *s)
{
   const s32 d8 = (s8)(insn & 0xFF);
   s32 d12 = insn & 0xFFF;
   int cond = 0, delay = 1, dyn = 0, call = 0, rts = 0;
   u32 tgt = 0;

   if (d12 & 0x800)
      d12 -= 0x1000;
   switch (k)
   {
   case KRK_bt:  cond = 1; delay = 0; tgt = pc + d8 * 2 + 4; break;
   case KRK_bf:  cond = 2; delay = 0; tgt = pc + d8 * 2 + 4; break;
   case KRK_bts: cond = 1; tgt = pc + d8 * 2 + 4; break;
   case KRK_bfs: cond = 2; tgt = pc + d8 * 2 + 4; break;
   case KRK_bra: tgt = pc + d12 * 2 + 4; break;
   case KRK_bsr: tgt = pc + d12 * 2 + 4; call = 1; break;
   case KRK_braf: dyn = 1; break;
   case KRK_bsrf: dyn = 1; call = 1; break;
   case KRK_jmp: dyn = 1; break;
   case KRK_jsr: dyn = 1; call = 1; break;
   case KRK_rts: dyn = 1; rts = 1; break;
   default: return 0;
   }
   s->cond = cond;
   s->delay = delay;
   s->dyn = dyn;
   s->call = call;
   s->rts = rts;
   s->tgt = tgt;
   return 1;
}

/* before the delay slot: a call's branchDepth and PR; a jump through a register: its target */
static void branch_call_target(int k, int m, u32 pc, const branch_shape *s)
{
   int v, a;

   if (s->call)
   {
      // if (interruptReturnAddress != 0) branchDepth++; PR = PC + 4
      emit_depth_inc();
      v = rget(XV);
      li32(v, pc + 4);
      put_x(v, OFF_PR);
   }
   if (s->dyn)
   {
      // the target, read before the delay slot runs; regs.PC = target - 2 while it runs
      if (k == KRK_braf || k == KRK_bsrf)
      {
         v = get_r(XV, m);
         a = rget(XA);
         li32(a, pc + 2);
         ppc_add(v, v, a);
         rput(a);
      }
      else
      {
         v = k == KRK_rts ? get_x(XV, OFF_PR) : get_r(XV, m);
         ppc_addi(v, v, -2);
      }
      put_x(v, OFF_PC);
   }
}

/* the fetch of the delay slot: SH2MappedMemoryReadWord (SH2UpdateABusAccess, the open row, the word) */
static void branch_dslot_fetch(const krblk *b, u32 pc, const branch_shape *s)
{
   const int dyn = s->dyn, rts = s->rts;
   const u32 tgt = s->tgt;
   int low, v, off, z;
   cold_rec *r;

   TAG(MEM);
   low = b->area == KRBLK_AREA_LWRAM;
   if (J.abus_known && J.abus_src >= 0)
      J.cold[J.abus_src].flag = 1;   /* the fetch counts on the flag */
   if (!J.abus_known)
   {
      z = rget(X0);
      ppc_lbz(z, RCTX, OFF_ABUS);
      ppc_cmpwi(z, 0);
      rput(z);
      r = cold_new(DELAY_FETCH, bc_fwd(BO_TRUE, BI_CR0_EQ));
      r->pc = tgt - 2;
      r->dyn = dyn;
      r->rts = rts;
      r->addr = pc + 2;
      J.abus_known = 1;
      J.abus_src = -1;
   }
   if (b->area != KRBLK_AREA_BIOS)   /* BIOS ROM: no open row, the word cannot change */
   {
      emit_row_const(low, pc + 2);
      off = rget(XB);
      li32(off, (pc + 2) & 0xFFFFF);
      v = rget(XV);   /* live into DELAY_RUN */
      ppc_lhzx(v, low ? RLW : RHW, off);
      ppc_cmplwi(v, b->dslot);
      rput2(v, off);
      r = cold_new(DELAY_RUN, bc_fwd(BO_FALSE, BI_CR0_EQ));
      r->pc = tgt - 2;
      r->dyn = dyn;
      r->rts = rts;
      r->addr = pc + 2;
   }
}

/* the delay slot (kind dk) and its cycles, then rts's interrupt-return test; returns whether it sets doNotInterrupt */
static int branch_dslot_run(const krblk *b, int dk, const branch_shape *s)
{
   const int dyn = s->dyn, rts = s->rts;
   const u32 tgt = s->tgt;
   int c, nodni, z;
   cold_rec *r;

   J.pc_mem = dyn;
   c = emit_native(dk, b->dslot, tgt - 2);
   J.pc_mem = 0;
   TAG(BODY);
   ppc_addi(RCYC, RCYC, c);
   nodni = sets_dni(dk);
   if (rts)
   {
      TAG(TEST);
      z = get_x(X0, OFF_IRA);
      ppc_cmpwi(z, 0);
      rput(z);
      r = cold_new(RTS_TAIL, bc_fwd(BO_FALSE, BI_CR0_EQ));
      r->dni = nodni;
   }
   return nodni;
}

/* a jump through a register after its delay slot: regs.PC (target - 2 unless C changed it) steps over the slot, as
   its handler does, then the jump cache's stub or the exit */
static void branch_dyn_exit(const krblk *b, int nodni)
{
   int a;

   TAG(STUB);
   a = get_x(XA, OFF_PC);
   ppc_addi(a, a, 2);
   if (krppc_jump_cache && !J.copy)
   {
      MEAS_EXIT(KRX_DYN);
      jmp_abs(cc_base + stub_jump[b->cpu][nodni != 0] * 4, 0);
      rput(a);   /* handed to the stub */
   }
   else
   {
      put_x(a, OFF_PC);
      if (nodni)
         store_dni();
      MEAS_EXIT(KRX_DYN);
      jmp_abs(cc_base + stub_exit * 4, 0);
   }
}

/* the last instruction of b is a branch: 1 when it was compiled, 0 when its handler must run */
int emit_branch(krblk *b, int k, u32 insn, u32 pc)
{
   const int m = (insn >> 8) & 15;
   branch_shape s;
   int cond, delay, dyn, nt = -1, dk = -1, nodni;
   u32 tgt;
   int mir_nt[MIRROR_REGS];

   if (!branch_shape_of(k, insn, pc, &s))
      return 0;
   cond = s.cond;
   delay = s.delay;
   dyn = s.dyn;
   tgt = s.tgt;
   if (insn == 0xAFFE)   /* SH2InfiniteLoop */
      return 0;
   if (delay && !dyn && word_at(tgt - 2) == 0x001B)
      return 0;   /* SH2KronosNotifyInterrupt during the delay slot would step regs.PC (= target - 2) over a sleep */
   if (delay && (dk = dslot_kind(b, dyn)) < 0)
      return 0;

   TAG(BODY);
   if (cond)
   {
      test_t();
      nt = bc_fwd(cond == 1 ? BO_TRUE : BO_FALSE, BI_CR0_EQ);   /* bt: T == 0, bf: T == 1 fall through */
   }
   memcpy(mir_nt, mirror, sizeof(mir_nt));
   if (!delay)
   {
      ppc_addi(RCYC, RCYC, 3);
      if (J.poll && tgt == b->pc)
         emit_poll_closed(b, &J.poll_info);
      end_link(tgt, 0);
   }
   else
   {
      ppc_addi(RCYC, RCYC, 2);
      branch_call_target(k, m, pc, &s);
      branch_dslot_fetch(b, pc, &s);
      nodni = branch_dslot_run(b, dk, &s);
      if (dyn)
         branch_dyn_exit(b, nodni);
      else
      {
         if (J.poll && tgt == b->pc && !nodni)
            emit_poll_closed(b, &J.poll_info);
         end_link(tgt, nodni);
      }
   }
   if (cond)
   {
      patch(nt, J.P);
      memcpy(mirror, mir_nt, sizeof(mir_nt));
      TAG(BODY);
      ppc_addi(RCYC, RCYC, 1);
      end_link(pc + 2, 0);
   }
   return 1;
}

void emit_cold(const cold_rec *r)
{
   int v, a, b, p;

   patch(r->site, J.P);
   mirror_reset();
   MEAS_COLD(r);
   switch (r->type)
   {
   case MEM_COLD:
      emit_mem_cold(r);
      break;
   case EXIT_PC:
      TAG(STUB);
      MEAS_EXIT(r->pcause);
      exit_pc(r->pc, r->dni);
      break;
   case EXIT_MEM:
      TAG(STUB);
      MEAS_EXIT(r->pcause);
      jmp_abs(cc_base + stub_exit * 4, 0);
      break;
   case EXIT_LINK:
      TAG(STUB);
      MEAS_EXIT(r->pcause);
      v = rget(XV);   /* the link record, what the run returns */
      li32(v, link_rec(r->k));
      a = rget(XA);
      li32(a, r->pc);
      put_x(a, OFF_PC);
      if (r->dni)
         store_dni();
      rput(v);
      jmp_abs(cc_base + stub_exit_ret * 4, 0);
      break;
   case DELAY_FETCH:
   case DELAY_RUN:
      // the delay slot in C, as SH2delay (regs.PC = target - 2), then back to the loop
      TAG(CALL);
      a = rget(XA);
      if (r->type == DELAY_RUN)
      {
         v = rget(XV);   /* the fetched word, from the block */
         ppc_mr(a, v);
         rput(v);
      }
      if (!r->dyn)
      {
         p = rget(XC);
         li32(p, r->pc);
         put_x(p, OFF_PC);
      }
      b = rget(XB);
      li32(b, r->addr);
      if (r->type == DELAY_FETCH)
      {
         ppc_mr(a, b);
         rput(b);
         call_fn((void *)krppc_delay_fetch, KRPPC_SIG_RD32);
      }
      else
         call_fn((void *)krppc_delay_run, KRPPC_SIG_WR32);
      if (r->rts)
         call_fn((void *)krppc_rts_tail, KRPPC_SIG_CTX);
      TAG(STUB);
      MEAS_EXIT(r->pcause);
      jmp_abs(cc_base + stub_exit * 4, 0);
      break;
   case RTS_TAIL:
      TAG(CALL);
      a = get_x(XA, OFF_PC);
      ppc_addi(a, a, 2);
      put_x(a, OFF_PC);
      if (r->dni)
         store_dni();
      call_fn((void *)krppc_rts_tail, KRPPC_SIG_CTX);
      TAG(STUB);
      MEAS_EXIT(r->pcause);
      jmp_abs(cc_base + stub_exit * 4, 0);
      break;
   }
}

/* a pure count loop, the block = nops and one dt Rn, then bf to its own
   start (Contra's slave 06012e7e: dt; bf), or bf/s with a nop in the delay slot. 0 when b is not one, else the
   cycles of an iteration that branches back (each nop / dt 1, bf taken 3; bf/s taken 2 + its delay slot 1), with
   *rn the counter and *ds 1 for bf/s. */
int count_loop(const krblk *b, int *rn, int *ds)
{
   const int n = b->n;
   const u16 last = n ? b->insn[n - 1] : 0;
   const u32 at = b->pc + 2 * (u32)(n - 1);
   int i, c = 0;

   if (n < 2 || n > 8 || ((last & 0xFF00) != 0x8B00 && (last & 0xFF00) != 0x8F00) ||
       at + 4 + (u32)((s32)(s8)(last & 0xFF) * 2) != b->pc)
      return 0;
   *rn = -1;
   for (i = 0; i < n - 1; i++)
   {
      const u16 w = b->insn[i];
      if (w == 0x0009)
         c++;
      else if ((w & 0xF0FF) == 0x4010 && *rn < 0)
      {
         *rn = (w >> 8) & 15;
         c++;
      }
      else
         return 0;
   }
   if (*rn < 0)
      return 0;
   *ds = (last & 0xFF00) == 0x8F00;
   if (*ds && (b->end != b->idx + (u32)n + 1 || b->dslot != 0x0009))
      return 0;
   return c + 3;   /* bf taken 3; bf/s 2 + the nop 1 */
}

/* At the block's entry (cycles c < budget B, or doNotInterrupt passed the test with c >= B): with R = Rn, iteration
   j (from 0) branches back and passes the loop tests after its instructions exactly when R - 1 - j != 0 and
   c + C * (j + 1) < B (the tests are on rising counts: the last one decides). So k = min(R - 1, (B - c - 1) / C)
   whole iterations (unsigned: R = 0 counts 2^32 - 1) change only Rn -= k, cycles += k * C and T = 0; the block then
   runs as always from its start. bf/s: each iteration also fetches the delay slot (SH2MappedMemoryReadWord: the bus
   flag, the open row, the word compared with the block's); the first iteration leaves them steady, so they are
   preconditions here (else this entry runs one iteration as usual and the next entry collapses). */
void emit_count_loop(const krblk *b, int rn, int cpi, int ds)
{
   int skip[6], ns = 0, i, s, sh = -1, z, f, v, a, cnt, c;

   for (i = 0; i < 8; i++)
      if (cpi == 1 << i)
         sh = i;
   TAG(BODY);
   if (ds)
   {
      const u32 da = b->pc + 2 * (u32)b->n;   /* the delay slot */
      z = rget(X0);
      ppc_lbz(z, RCTX, OFF_ABUS);
      ppc_cmpwi(z, 0);
      rput(z);
      skip[ns++] = bc_fwd(BO_TRUE, BI_CR0_EQ);
      if (b->area != KRBLK_AREA_BIOS)
      {
         const int low = b->area == KRBLK_AREA_LWRAM;
         const u32 var = A(low ? (void *)&lastLWRamBankCol : (void *)&lastHWRamBankCol);
         f = rget(XF);
         c = rget(XC);
         ppc_lis(f, HA16(var));
         ppc_lwz(c, f, LO16(var));
         ppc_cmplwi(c, low ? (da >> 11) & 0x1FF : (da >> 10) & 0x3FF);
         rput2(f, c);
         skip[ns++] = bc_fwd(BO_FALSE, BI_CR0_EQ);
         a = rget(XB);
         v = rget(XV);
         li32(a, da & 0xFFFFF);
         ppc_lhzx(v, low ? RLW : RHW, a);
         ppc_cmplwi(v, b->dslot);
         rput2(a, v);
         skip[ns++] = bc_fwd(BO_FALSE, BI_CR0_EQ);
      }
   }
   ppc_cmplw(RCYC, RBUD);
   skip[ns++] = bc_fwd(BO_FALSE, BI_CR0_LT);
   cnt = rget(XB);   /* k */
   c = rget(XC);
   ppc_subf(cnt, RCYC, RBUD);
   ppc_addi(cnt, cnt, -1);
   if (sh >= 0)
      ppc_srwi(cnt, cnt, sh);
   else
   {
      ppc_li(c, cpi);
      ppc_divwu(cnt, cnt, c);
   }
   v = get_r(XV, rn);
   a = rget(XA);
   ppc_addi(a, v, -1);
   ppc_cmplw(a, cnt);
   s = bc_fwd(BO_FALSE, BI_CR0_LT);
   ppc_mr(cnt, a);
   rput(a);
   patch(s, J.P);
   ppc_cmpwi(cnt, 0);
   skip[ns++] = bc_fwd(BO_TRUE, BI_CR0_EQ);
   ppc_subf(v, cnt, v);
   put_r(v, rn);
   if (sh >= 0)
      ppc_slwi(c, cnt, sh);
   else
      ppc_mullw(c, cnt, c);
   ppc_add(RCYC, RCYC, c);
   rput(c);
   set_t_const(0);
   MEAS_COUNT_LOOP(cnt);
   rput(cnt);
   for (i = 0; i < ns; i++)
      patch(skip[i], J.P);
   mirror_reset();   /* the paths join */
}
